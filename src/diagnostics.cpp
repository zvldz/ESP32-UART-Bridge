#include "diagnostics.h"
#include "logging.h"
#include "crashlog.h"
#include "reset_reason.h"
#include "esp_system.h"
#include "uart/uart_dma.h"
#include "types.h"
#include "protocols/udp_sender.h"
#include <Arduino.h>
#include "esp_heap_caps.h"

// External object from main.cpp
extern BridgeMode bridgeMode;

// Global access to context (for TaskScheduler callbacks)
static BridgeContext* g_bridgeContext = nullptr;

void setBridgeContext(BridgeContext* ctx) {
    g_bridgeContext = ctx;
}

BridgeContext* getBridgeContext() {
    return g_bridgeContext;
}

// Print boot information to Serial (only for critical reset reasons)
void printBootInfo() {
    // Get reset reason
    esp_reset_reason_t reason = esp_reset_reason();

    // Only output to Serial for abnormal reset reasons
    if (isAbnormalReset(reason)) {

#if defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
        // S3 boards with USB CDC - output to USB Serial (original behavior)
        Serial.begin(115200);
        vTaskDelay(pdMS_TO_TICKS(100));

        Serial.println("\n\n=== BOOT INFO ===");
        Serial.print("CRASH DETECTED! Reset reason: ");
        Serial.println(crashlog_get_reset_reason_string(reason));
        Serial.println("===================\n");
        Serial.flush();
        // No Serial.end(): it would drop the USB COM port on the PC
        vTaskDelay(pdMS_TO_TICKS(50));
#else
        // MiniKit/WROOM - output to UART0 (CP2104 USB-Serial)
        Serial0.begin(115200);
        vTaskDelay(pdMS_TO_TICKS(100));

        Serial0.println("\n\n=== BOOT INFO ===");
        Serial0.print("CRASH DETECTED! Reset reason: ");
        Serial0.println(crashlog_get_reset_reason_string(reason));
        Serial0.println("===================\n");
        Serial0.flush();

        Serial0.end();
        vTaskDelay(pdMS_TO_TICKS(50));
#endif
    }
}

// System diagnostics - merged into runAllStacksDiagnostics() (called every 10s)

// Helper function for device1 role names
const char* getDevice1RoleName(uint8_t role) {
  switch(role) {
    case D1_UART1: return "UART Bridge";
    case D1_SBUS_IN: return "SBUS Input";
    case D1_CRSF_IN: return "CRSF Input";
    default: return "Unknown";
  }
}

// Helper function for device2 role names
const char* getDevice2RoleName(uint8_t role) {
  switch(role) {
    case D2_NONE: return "Disabled";
    case D2_UART2: return "UART2";
    case D2_USB: return "USB";
    case D2_SBUS_IN: return "SBUS Input";
    case D2_SBUS_OUT: return "SBUS Output";
    case D2_USB_SBUS_TEXT: return "USB SBUS Text";
    case D2_USB_LOG: return "USB Logger";
    case D2_USB_CRSF_TEXT: return "USB CRSF Text";
    case D2_USB_CRSF_BRIDGE: return "USB CRSF Bridge";
    default: return "Unknown";
  }
}

// Helper function for device3 role names
const char* getDevice3RoleName(uint8_t role) {
  switch(role) {
    case D3_NONE: return "Disabled";
    case D3_UART3_MIRROR: return "UART3 Mirror";
    case D3_UART3_BRIDGE: return "UART3 Bridge";
    case D3_UART3_LOG: return "UART3 Logger";
    case D3_SBUS_IN: return "SBUS Input";
    case D3_SBUS_OUT: return "SBUS Output";
    case D3_CRSF_BRIDGE: return "CRSF Bridge";
    default: return "Unknown";
  }
}

// Helper function for device4 role names
const char* getDevice4RoleName(uint8_t role) {
  switch(role) {
    case D4_NONE: return "Disabled";
    case D4_NETWORK_BRIDGE: return "Network Bridge";
    case D4_LOG_NETWORK: return "Network Logger";
    case D4_SBUS_UDP_TX: return "SBUS→UDP (TX only)";
    case D4_SBUS_UDP_RX: return "UDP→SBUS (RX only)";
    case D4_CRSF_TEXT: return "CRSF Text Output";
    case D4_NMEA_TCP: return "NMEA TCP Server";
    default: return "Unknown";
  }
}

#if defined(MINIKIT_BT_ENABLED)
// Helper function for device5 role names (Bluetooth SPP)
const char* getDevice5RoleName(uint8_t role) {
  switch(role) {
    case D5_NONE: return "Disabled";
    case D5_BT_BRIDGE: return "Bluetooth Bridge";
    case D5_BT_SBUS_TEXT: return "BT SBUS Text";
    case D5_BT_CRSF_TEXT: return "BT CRSF Text";
    default: return "Unknown";
  }
}
#endif

#if defined(BLE_ENABLED)
// Helper function for device5 role names (BLE)
const char* getDevice5RoleName(uint8_t role) {
  switch(role) {
    case D5_NONE: return "Disabled";
    case D5_BT_BRIDGE: return "BLE Bridge";
    case D5_BT_SBUS_TEXT: return "BLE SBUS Text";
    case D5_BT_CRSF_TEXT: return "BLE CRSF Text";
    default: return "Unknown";
  }
}
#endif

// Separate diagnostic functions for TaskScheduler

void runBridgeActivityLog() {
    if (!g_bridgeContext) return;

    const char* mode = (*g_bridgeContext->system.bridgeMode == BRIDGE_NET) ? "Network" : "Standalone";

    log_msg(LOG_DEBUG, "UART bridge alive [%s mode]: D1 RX=%lu TX=%lu bytes",
            mode,
            g_deviceStats.device1.rxBytes.load(std::memory_order_relaxed),
            g_deviceStats.device1.txBytes.load(std::memory_order_relaxed));
}

void runAllStacksDiagnostics() {
    uint32_t freeHeap = ESP.getFreeHeap();
    uint32_t minFreeHeap = ESP.getMinFreeHeap();

    // Determine log level based on memory thresholds
    LogLevel logLevel = LOG_DEBUG;
    if (freeHeap < 10000) logLevel = LOG_ERROR;
    else if (freeHeap < 20000) logLevel = LOG_WARNING;

    char msg[256];
    int offset = 0;

    // Stack watermarks
    UBaseType_t currentStack = uxTaskGetStackHighWaterMark(NULL);
    offset += snprintf(msg + offset, sizeof(msg) - offset, "Main=%dB", currentStack);

    extern TaskHandle_t uartBridgeTaskHandle;
    if (uartBridgeTaskHandle) {
        UBaseType_t uartStack = uxTaskGetStackHighWaterMark(uartBridgeTaskHandle);
        offset += snprintf(msg + offset, sizeof(msg) - offset, " UART=%dB", uartStack);
    }

    if (bridgeMode == BRIDGE_NET) {
        TaskHandle_t wifiTask = xTaskGetHandle("wifi");
        if (wifiTask) {
            offset += snprintf(msg + offset, sizeof(msg) - offset, " WiFi=%dB",
                               (int)uxTaskGetStackHighWaterMark(wifiTask));
        }
        TaskHandle_t sysEvtTask = xTaskGetHandle("sys_evt");
        if (sysEvtTask) {
            offset += snprintf(msg + offset, sizeof(msg) - offset, " SysEvt=%dB",
                               (int)uxTaskGetStackHighWaterMark(sysEvtTask));
        }
        // Web server callbacks run here
        TaskHandle_t asyncTcpTask = xTaskGetHandle("async_tcp");
        if (asyncTcpTask) {
            offset += snprintf(msg + offset, sizeof(msg) - offset, " Web=%dB",
                               (int)uxTaskGetStackHighWaterMark(asyncTcpTask));
        }
    }

    TaskHandle_t senderTask = xTaskGetHandle("sender_task");
    if (senderTask) {
        offset += snprintf(msg + offset, sizeof(msg) - offset, " Send=%dB",
                           (int)uxTaskGetStackHighWaterMark(senderTask));
    }
    TaskHandle_t uartEvtTask = xTaskGetHandle("uart_dma_event");
    if (uartEvtTask) {
        offset += snprintf(msg + offset, sizeof(msg) - offset, " UartEvt=%dB",
                           (int)uxTaskGetStackHighWaterMark(uartEvtTask));
    }
    TaskHandle_t bleHostTask = xTaskGetHandle("nimble_host");
    if (bleHostTask) {
        offset += snprintf(msg + offset, sizeof(msg) - offset, " BLE=%dB",
                           (int)uxTaskGetStackHighWaterMark(bleHostTask));
    }

    // Heap + PSRAM
    size_t psramFree = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t psramTotal = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);

    snprintf(msg + offset, sizeof(msg) - offset,
             " | Heap=%u/%u (min=%u) MaxBlk=%dB | PSRAM=%zu/%zuKB",
             freeHeap, ESP.getHeapSize(), minFreeHeap,
             ESP.getMaxAllocHeap(), psramFree/1024, psramTotal/1024);

    log_msg(logLevel, "%s", msg);
}

#ifdef DEBUG
// Force output to serial for critical debugging
// Useful when normal logging system is not available
void forceSerialLog(const char* format, ...) {
    // Check the driver itself rather than a "begun once" flag: boot code
    // (clearBootloaderSerialBuffer) calls Serial.end() in between, and a stale
    // flag would silently drop every message until something re-begins UART0
    if (!uart_is_driver_installed(UART_NUM_0)) {
        Serial.begin(115200);
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    // Use stack buffer to avoid heap allocation
    char buffer[256];

    // Format the message
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);

    // Output with prefix (leading \n ensures clean line after partial output from other components)
    Serial.print("\nFORCE_LOG: ");
    Serial.println(buffer);
    Serial.flush();
}
#endif


