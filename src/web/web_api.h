#ifndef WEB_API_H
#define WEB_API_H

#include <Arduino.h>
#include <ESPAsyncWebServer.h>

// Web API constants
#define MS_TO_SECONDS           1000
#define IP_ADDRESS_BUFFER_SIZE  15

// Generate logs JSON
void writeLogsJson(Print& output);

// API handlers for async web server
void handleLogs(AsyncWebServerRequest *request);
void handleSaveJson(AsyncWebServerRequest *request);
void handleResetStats(AsyncWebServerRequest *request);
void handleCrashLogJson(AsyncWebServerRequest *request);
void handleClearCrashLog(AsyncWebServerRequest *request);
void handleExportConfig(AsyncWebServerRequest *request);
void handleFactoryReset(AsyncWebServerRequest *request);
void handleImportConfig(AsyncWebServerRequest *request);
void handleClientIP(AsyncWebServerRequest *request);
void handleAfterConnect(AsyncWebServerRequest *request);
void handleResetBridge(AsyncWebServerRequest *request);
void handleSaveParams(AsyncWebServerRequest *request);
void handleUartCmdsGet(AsyncWebServerRequest *request);
void handleUartCmdsSave(AsyncWebServerRequest *request);
void handleUartSend(AsyncWebServerRequest *request);
void handleJsonBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total);
void handleSbusSetSource(AsyncWebServerRequest *request);
void handleSbusSetMode(AsyncWebServerRequest *request);
void handleSbusStatus(AsyncWebServerRequest *request);
void handleRcChannels(AsyncWebServerRequest *request);
void handleTestCrash(AsyncWebServerRequest *request);

// New split API endpoints (Alpine.js refactoring)
void handleApiConfig(AsyncWebServerRequest *request);
void handleApiStatus(AsyncWebServerRequest *request);
void handleApiHeap(AsyncWebServerRequest *request);
void handleTimeSync(AsyncWebServerRequest *request);

#endif // WEB_API_H