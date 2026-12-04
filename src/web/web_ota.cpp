#include "web_ota.h"
#include "web_interface.h"
#include "logging.h"
#include "../uart/uart_interface.h"
#include "scheduler_tasks.h"
#include <Update.h>
#include <ESPAsyncWebServer.h>

// External objects from main.cpp
extern UartInterface* uartBridgeSerial;
extern TaskHandle_t uartBridgeTaskHandle;
extern SystemState systemState;

// Request that owns the running update (between Update.begin() and
// Update.end()/abort); nullptr when no update is in progress
static AsyncWebServerRequest* otaOwner = nullptr;
// Set only when Update.end() verified the image and set the boot partition
static bool otaSucceeded = false;
// Reason of the last failure, reported by the completion handler
static const char* otaError = nullptr;

// Undo everything an update changed: library state, the WiFi timeout guard
// and the suspended bridge task. Used by every failure path, including a
// client that disconnects mid-upload (no final chunk and no completion
// handler in that case).
static void otaAbortAndRecover(const char* why) {
    otaError = Update.hasError() ? Update.errorString() : why;
    if (Update.isRunning()) {
        Update.abort();  // Resets the library so the next begin() can succeed
    }
    otaOwner = nullptr;
    systemState.firmwareUpdateInProgress = false;
    if (uartBridgeTaskHandle) {
        vTaskResume(uartBridgeTaskHandle);
    }
    log_msg(LOG_WARNING, "Firmware update aborted: %s", why);
}

// Handle OTA update for async web server
void handleOTA(AsyncWebServerRequest *request, const String& filename, size_t index, uint8_t *data, size_t len, bool final) {
    static unsigned long lastProgress = 0;

    // Block OTA in USB Host mode
    extern Config config;
    if (config.usb_mode == USB_MODE_HOST) {
        if (!index) {  // First chunk - send error once
            log_msg(LOG_ERROR, "OTA update blocked: Not supported in USB Host mode");
        }
        return;  // Silently ignore all chunks
    }

    if (!index) {
        // File start - this is the first chunk
        if (otaOwner) {
            // Another upload owns the update; leave its state untouched
            log_msg(LOG_ERROR, "Firmware update rejected: another update is in progress");
            return;
        }

        log_msg(LOG_INFO, "Firmware update started: %s", filename.c_str());
        otaSucceeded = false;
        otaError = nullptr;
        lastProgress = 0;

        // Set firmware update flag to prevent WiFi timeout reboot
        systemState.firmwareUpdateInProgress = true;

        // Suspend UART tasks during update to prevent interference
        if (uartBridgeTaskHandle) {
            log_msg(LOG_DEBUG, "Suspending UART bridge task for OTA update");
            vTaskSuspend(uartBridgeTaskHandle);
        }

        // Ensure all UART data is flushed before starting update
        if (uartBridgeSerial) {
            uartBridgeSerial->flush();
            vTaskDelay(pdMS_TO_TICKS(100)); // Give time for flush to complete
        }

        if (!Update.begin(UPDATE_SIZE_UNKNOWN)) { // Start with max available size
            log_msg(LOG_ERROR, "Failed to begin firmware update: %s", Update.errorString());
            otaAbortAndRecover("begin failed");
            return;
        }

        otaOwner = request;

        // A dropped connection destroys the request without a final chunk:
        // release the bridge and the library instead of staying suspended
        request->onDisconnect([request]() {
            if (otaOwner == request) {
                otaAbortAndRecover("client disconnected during upload");
            }
        });
    }

    if (otaOwner != request) {
        return;  // Not the owner (rejected or already failed) - ignore data
    }

    if (len) {
        // Write firmware chunk
        if (Update.write(data, len) != len) {
            log_msg(LOG_ERROR, "Firmware write failed: %s", Update.errorString());
            otaAbortAndRecover("write failed");
            return;
        }

        // Show progress occasionally
        unsigned long progress = Update.progress();
        if (progress - lastProgress > 50000) { // Log every 50KB
            log_msg(LOG_DEBUG, "Firmware update progress: %lu bytes", progress);
            lastProgress = progress;
        }
    }

    if (final) {
        // File end - finalize update
        if (Update.end(true)) { // True to set the size to the current progress
            log_msg(LOG_INFO, "Firmware update successful: %zu bytes", index + len);
            log_msg(LOG_INFO, "Rebooting device...");
            otaOwner = nullptr;
            otaSucceeded = true;
            // Note: No need to reset flag here - device will reboot
        } else {
            log_msg(LOG_ERROR, "Firmware update failed at end: %s", Update.errorString());
            otaAbortAndRecover("end failed");
        }
    }
}

// Handle update end for async web server
void handleUpdateEnd(AsyncWebServerRequest *request) {
    extern Config config;

    // Check if OTA was blocked
    if (config.usb_mode == USB_MODE_HOST) {
        request->send(400, "application/json",
            "{\"status\":\"error\",\"message\":\"Firmware update not supported in USB Host mode. Please switch to USB Device mode first.\"}");
        return;
    }

    if (otaSucceeded) {
        request->send(200, "application/json",
            "{\"status\":\"ok\",\"message\":\"Firmware updated successfully! Device rebooting...\"}");

        scheduleReboot(3000);
        return;
    }

    // Body ended without a final chunk while this request still owns the update
    if (otaOwner == request) {
        otaAbortAndRecover("upload incomplete");
    }

    // The web UI adds the "Update failed: " prefix itself
    String errorMsg = "{\"status\":\"error\",\"message\":\"";
    errorMsg += otaError ? otaError : "no firmware data received";
    errorMsg += "\"}";
    request->send(400, "application/json", errorMsg);
}
