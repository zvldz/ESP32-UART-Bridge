#ifndef ESP32_BRIDGE_WEBSERVER_H
#define ESP32_BRIDGE_WEBSERVER_H

#include "types.h"
#include <ESPAsyncWebServer.h>
#include <AsyncWebSocket.h>
#include <functional>

// Web interface constants
#define HTTP_PORT                   80
#define ASCII_PRINTABLE_THRESHOLD   32
#define MAX_IMPORT                  (32 * 1024)  // 32 KiB limit for config import

// Config import upload state, kept in the request's _tempObject. The library
// free()s _tempObject with the request, so it is allocated with calloc();
// the buffer itself is released by the import handlers
struct ImportData {
    char* ptr;          // MAX_IMPORT + 1 buffer (PSRAM if available)
    size_t len;
    bool complete;      // Final chunk received
    bool tooLarge;      // Exceeded MAX_IMPORT (buffer already released)
    bool allocFailed;   // Buffer could not be allocated
};

// Web server interface
void webserver_init(Config* config, SystemState* state);
void webserver_stop();  // Stop listening (object kept for its open connections)

// Terminal WebSocket - push buffered data to connected clients
void terminal_ws_poll();

// Page handlers
void handleHelp(AsyncWebServerRequest *request);
void handleSuccess(AsyncWebServerRequest *request);
void handleNotFound(AsyncWebServerRequest *request);
void handleReboot(AsyncWebServerRequest *request);
void handleTerminalClear(AsyncWebServerRequest *request);

#endif // ESP32_BRIDGE_WEBSERVER_H