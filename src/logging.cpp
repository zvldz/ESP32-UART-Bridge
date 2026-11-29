#include "logging.h"
#include <Arduino.h>
#include "types.h"
#include "usb/usb_interface.h"
#include "config.h"
#include "uart/uart_interface.h"
#include "uart/uart_dma.h"
#include "defines.h"

// External objects
extern SemaphoreHandle_t logMutex;
extern Config config;
extern SystemState systemState;

// Device 3 UART interface (for D3_UART3_LOG mode)
extern UartInterface* device3Serial;

// UDP log buffer definitions - allocated only when Device 4 is in logger role
uint8_t* udpLogBuffer = nullptr;
int udpLogHead = 0;
int udpLogTail = 0;
SemaphoreHandle_t udpLogMutex = nullptr;

// Logging system internal data
static String logBuffer[LOG_BUFFER_SIZE];
static int logIndex = 0;
static int logCount = 0;
static bool initialized = false;

// UART logger interface - now using UartInterface instead of HardwareSerial
static UartInterface* logSerial = nullptr;

// USB logger interface (for D2_USB_LOG mode)
static UsbInterface* logUsb = nullptr;

// Serialises the free-space check and the write on the UART/USB log ports:
// log_msg() runs in several tasks, and two callers that both saw enough room
// would make the second write block until the port drains. Taken with no
// wait - a line that finds the port busy is skipped on that port only. One lock
// per port, so a busy USB log does not also cost the line on UART3
static SemaphoreHandle_t uartLogMutex = nullptr;
static SemaphoreHandle_t usbLogMutex = nullptr;

// Helper function to get short level name
const char* getLogLevelName(LogLevel level) {
    switch(level) {
        case LOG_OFF:     return "OFF";
        case LOG_ERROR:   return "ERR";
        case LOG_WARNING: return "WRN";  
        case LOG_INFO:    return "INF";
        case LOG_DEBUG:   return "DBG";
        default:          return "???";
    }
}

// Initialize logging system
void logging_init() {
    if (!initialized) {
        for (int i = 0; i < LOG_BUFFER_SIZE; i++) {
            logBuffer[i] = "";
            logBuffer[i].reserve(128);  // Pre-allocate memory
        }
        initialized = true;
    }
    logIndex = 0;
    logCount = 0;

    // Always allocate UDP log buffer at startup to capture early logs
    // Will be freed later if Device 4 is not in logger role
    if (!udpLogBuffer) {
        udpLogBuffer = (uint8_t*)malloc(UDP_LOG_BUFFER_SIZE);
        if (udpLogBuffer) {
            memset(udpLogBuffer, 0, UDP_LOG_BUFFER_SIZE);
        }
    }
    if (!udpLogMutex) {
        udpLogMutex = xSemaphoreCreateMutex();
    }
    if (!uartLogMutex) {
        uartLogMutex = xSemaphoreCreateMutex();
    }
    if (!usbLogMutex) {
        usbLogMutex = xSemaphoreCreateMutex();
    }
    udpLogHead = 0;
    udpLogTail = 0;
}

// Free UDP log buffer if not needed (call after config_load)
void logging_free_udp_if_unused() {
    if (config.device4.role != D4_LOG_NETWORK) {
        if (udpLogBuffer) {
            free(udpLogBuffer);
            udpLogBuffer = nullptr;
        }
        if (udpLogMutex) {
            vSemaphoreDelete(udpLogMutex);
            udpLogMutex = nullptr;
        }
    }
}

// Initialize UART logging on Device 3
void logging_init_uart() {
    // Check if Device 3 is configured for UART logging
    if (config.device3.role != D3_UART3_LOG) {
        return;
    }

    // Use existing device3Serial interface
    logSerial = device3Serial;

    if (logSerial) {
        log_msg(LOG_INFO, "UART logging using existing Device 3 interface (D3_UART3_LOG mode)");
    } else {
        log_msg(LOG_ERROR, "Device 3 UART interface not available for logging");
    }
}

// Initialize USB logging on Device 2
void logging_init_usb(UsbInterface* usb) {
    if (config.device2.role != D2_USB_LOG) {
        return;
    }

    logUsb = usb;

    if (logUsb) {
        log_msg(LOG_INFO, "USB logging using Device 2 interface (D2_USB_LOG mode)");
    } else {
        log_msg(LOG_ERROR, "USB interface not available for logging");
    }
}

// Printf-style logging - thread-safe and heap-safe
void log_msg(LogLevel level, const char* fmt, ...) {
    if (!fmt) return;
    
    // Stack buffer for formatted message
    char msgBuf[256];
    
    // Format the message
    va_list args;
    va_start(args, fmt);
    vsnprintf(msgBuf, sizeof(msgBuf), fmt, args);
    va_end(args);

    // Ensure null termination
    msgBuf[sizeof(msgBuf) - 1] = '\0';
    
    // Check if this message should be logged to web interface
    bool shouldLogToWeb = (config.log_level_web != LOG_OFF && level <= config.log_level_web);
    
    // Web interface logging (with mutex)
    if (shouldLogToWeb && xSemaphoreTake(logMutex, 0) == pdTRUE) {
        unsigned long uptimeMs = millis();
        unsigned long seconds = uptimeMs / 1000;
        unsigned long ms = uptimeMs % 1000;

        // Format directly into a temporary buffer
        char tempBuf[300];
        int webLen = snprintf(tempBuf, sizeof(tempBuf), "[%lu.%lus][%s] %s",
                              seconds, ms/100, getLogLevelName(level), msgBuf);

        // Ensure null termination and check length
        if (webLen > 0 && webLen < (int)sizeof(tempBuf)) {
            // Only now assign to String in one operation
            logBuffer[logIndex] = tempBuf;
        } else {
            // Fallback for too long messages
            logBuffer[logIndex] = "[LOG TOO LONG]";
        }

        logIndex = (logIndex + 1) % LOG_BUFFER_SIZE;
        if (logCount < LOG_BUFFER_SIZE) {
            logCount++;
        }
        xSemaphoreGive(logMutex);
    }
    
    // UART logging (non-blocking)
    if (logSerial && config.device3.role == D3_UART3_LOG &&
        config.log_level_uart != LOG_OFF && level <= config.log_level_uart) {

        // Format for UART with timestamp
        char uartBuf[320];
        unsigned long uptimeMs = millis();
        unsigned long seconds = uptimeMs / 1000;
        unsigned long ms = uptimeMs % 1000;

        int uartLen = snprintf(uartBuf, sizeof(uartBuf),
                              "[%lu.%lus][%s] %s\r\n",
                              seconds, ms/100, getLogLevelName(level), msgBuf);

        if (uartLen > 0 && uartLen < (int)sizeof(uartBuf) &&
            uartLogMutex && xSemaphoreTake(uartLogMutex, 0) == pdTRUE) {
            // Non-blocking write: only if the whole line fits
            if (logSerial->availableForWrite() > uartLen) {
                logSerial->write(reinterpret_cast<const uint8_t*>(uartBuf), uartLen);
            }
            xSemaphoreGive(uartLogMutex);
        }
    }
    
    // USB logging (non-blocking, same format as UART)
    if (logUsb && config.device2.role == D2_USB_LOG &&
        config.log_level_uart != LOG_OFF && level <= config.log_level_uart) {

        char usbBuf[320];
        unsigned long uptimeMs = millis();
        unsigned long seconds = uptimeMs / 1000;
        unsigned long ms = uptimeMs % 1000;

        int usbLen = snprintf(usbBuf, sizeof(usbBuf),
                              "[%lu.%lus][%s] %s\r\n",
                              seconds, ms/100, getLogLevelName(level), msgBuf);

        if (usbLen > 0 && usbLen < (int)sizeof(usbBuf) &&
            usbLogMutex && xSemaphoreTake(usbLogMutex, 0) == pdTRUE) {
            if (logUsb->availableForWrite() > usbLen) {
                logUsb->write(reinterpret_cast<const uint8_t*>(usbBuf), usbLen);
            }
            xSemaphoreGive(usbLogMutex);
        }
    }

    // Network logging
    if (systemState.networkActive &&
        config.device4.role == D4_LOG_NETWORK &&
        config.log_level_network != LOG_OFF &&
        level <= config.log_level_network &&
        udpLogBuffer && udpLogMutex) {

        // Format for network
        char netBuf[320];
        unsigned long uptimeMs = millis();
        unsigned long seconds = uptimeMs / 1000;
        unsigned long ms = uptimeMs % 1000;

        int netLen = snprintf(netBuf, sizeof(netBuf),
                             "[%lu.%lus][%s] %s\n",
                             seconds, ms/100, getLogLevelName(level), msgBuf);

        // Add to ring buffer (non-blocking)
        if (netLen > 0 && netLen < sizeof(netBuf) &&
            xSemaphoreTake(udpLogMutex, 0) == pdTRUE) {

            // Copy to ring buffer - whole lines only: a partial line would be
            // glued to the next one at the receiver. One slot stays empty to
            // tell a full ring from an empty one
            int freeBytes = (udpLogTail - udpLogHead - 1 + UDP_LOG_BUFFER_SIZE) % UDP_LOG_BUFFER_SIZE;
            if (netLen <= freeBytes) {
                for (int i = 0; i < netLen; i++) {
                    udpLogBuffer[udpLogHead] = netBuf[i];
                    udpLogHead = (udpLogHead + 1) % UDP_LOG_BUFFER_SIZE;
                }
            }

            xSemaphoreGive(udpLogMutex);
        }
    }
}

// Return logs for web interface
void logging_get_recent_logs(String* buffer, int maxCount, int* actualCount) {
    if (xSemaphoreTake(logMutex, 100) == pdTRUE) {
        *actualCount = 0;
        int maxEntries = min(maxCount, logCount);

        int startIndex;
        if (logCount < LOG_BUFFER_SIZE) {
            startIndex = max(0, logCount - maxEntries);
        } else {
            startIndex = (logIndex - maxEntries + LOG_BUFFER_SIZE) % LOG_BUFFER_SIZE;
        }

        for (int i = 0; i < maxEntries; i++) {
            int index = (startIndex + i) % LOG_BUFFER_SIZE;
            if (logBuffer[index].length() > 0) {
                buffer[*actualCount] = logBuffer[index];
                (*actualCount)++;
            }
        }

        xSemaphoreGive(logMutex);
    }
}

// Clear all logs
void logging_clear() {
    if (xSemaphoreTake(logMutex, 100) == pdTRUE) {
        logIndex = 0;
        logCount = 0;
        for (int i = 0; i < LOG_BUFFER_SIZE; i++) {
            logBuffer[i].clear();
        }
        xSemaphoreGive(logMutex);
    }
}