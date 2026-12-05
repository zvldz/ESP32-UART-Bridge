// Standard ESP32 includes
#include <Arduino.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <ESPAsyncWebServer.h>
#include "esp_heap_caps.h"

// Local includes
#include "web_interface.h"
#include "web_api.h"
#include "web_ota.h"
#include "logging.h"
#include "config.h"
#include "defines.h"
#include "../protocols/terminal_parser.h"
#include "../uart/uart1_tx_service.h"
#include "../uart/uart_interface.h"
#include "../usb/usb_interface.h"
#include "scheduler_tasks.h"

// Include generated web content
#include "webui_gen/web_content.h"

#include "freertos/semphr.h"
#include "esp_wifi.h"

// External objects from main.cpp
extern Config config;
extern SystemState systemState;
extern BridgeMode bridgeMode;
extern Preferences preferences;
extern UsbInterface* usbInterface;

// Local objects - created on demand
AsyncWebServer* server = nullptr;
AsyncWebSocket* terminalWs = nullptr;

// Indicates whether the web server was successfully started
static bool webServerInitialized = false;

// Helper function for gzipped responses
static void sendGzippedResponse(AsyncWebServerRequest* request, const char* contentType,
                               const uint8_t* data, size_t len) {
    AsyncWebServerResponse *response = request->beginResponse_P(200, contentType, data, len);
    response->addHeader("Content-Encoding", "gzip");
    response->addHeader("Cache-Control", "public, max-age=31536000, immutable");
    request->send(response);
}

// Body handler for small JSON POSTs: collects the body into a null-terminated
// _tempObject buffer (freed by the library). `total` is the client's
// Content-Length: 0 for chunked transfer and otherwise unbounded, so it is
// checked before it sizes the buffer
template <size_t MAX_BODY>
static void collectJsonBody(AsyncWebServerRequest *request, uint8_t *data, size_t len,
                            size_t index, size_t total) {
    if (index == 0) {
        if (total == 0 || total > MAX_BODY) {
            request->send(413, "application/json",
                "{\"status\":\"error\",\"message\":\"Request body missing Content-Length or too large\"}");
            return;
        }
        request->_tempObject = malloc(total + 1);
        if (!request->_tempObject) return;
    }
    if (request->_tempObject && index + len <= total) {
        memcpy(static_cast<char*>(request->_tempObject) + index, data, len);
        if (index + len == total) {
            static_cast<char*>(request->_tempObject)[total] = '\0';
        }
    }
}


// Initialize web server in NETWORK mode
void webserver_init(Config* config, SystemState* state) {
    log_msg(LOG_INFO, "Starting Network Mode");

    state->networkActive = true;
    state->networkStartTime = millis();
    
    // Create async web server
    server = new AsyncWebServer(HTTP_PORT);

    // Low-memory guard: the library creates responses with plain new, which
    // reboots the board when the heap is exhausted. Parallel browser requests
    // can drain the heap, so a GET arriving with too little internal RAM is
    // dropped without a response - the page polls again shortly. POST is
    // exempt: its body (OTA image, config) has already been processed by now
    server->addMiddleware([](AsyncWebServerRequest* request, ArMiddlewareNext next) {
        static constexpr size_t MIN_FREE_HEAP = 10240;
        static constexpr size_t MIN_FREE_BLOCK = 4096;
        static uint32_t droppedSinceLog = 0;
        static uint32_t lastLogMs = 0;

        if (request->method() == HTTP_GET) {
            size_t freeHeap = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
            size_t freeBlock = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
            if (freeHeap < MIN_FREE_HEAP || freeBlock < MIN_FREE_BLOCK) {
                droppedSinceLog++;
                uint32_t now = millis();
                if (now - lastLogMs >= 1000) {
                    log_msg(LOG_WARNING, "Web: low memory (heap=%u blk=%u), %u requests dropped",
                            (unsigned)freeHeap, (unsigned)freeBlock, (unsigned)droppedSinceLog);
                    droppedSinceLog = 0;
                    lastLogMs = now;
                }
                request->abort();
                return;
            }
        }
        next();
    });

    // Setup main page with gzip compression
    server->on("/", HTTP_GET, [](AsyncWebServerRequest *request){
        AsyncWebServerResponse *response = request->beginResponse_P(200, "text/html", HTML_INDEX_GZ, HTML_INDEX_GZ_LEN);
        response->addHeader("Content-Encoding", "gzip");
        request->send(response);
    });

    // Setup API routes
    // /save accepts JSON body
    server->on("/save", HTTP_POST,
        [](AsyncWebServerRequest *request) {
            // Called after body is received
            handleSaveJson(request);
        },
        nullptr,  // No file upload handler
        [](AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) {
            // Body handler - accumulate JSON data. `total` is the client's
            // Content-Length: it is 0 for chunked transfer encoding and
            // otherwise unbounded, so it must be validated before it sizes
            // the buffer (the UI sends ~1.5 KB; 8 KB leaves ample margin)
            static constexpr size_t MAX_SAVE_BODY = 8192;
            if (index == 0) {
                if (total == 0 || total > MAX_SAVE_BODY) {
                    request->send(413, "application/json",
                        "{\"status\":\"error\",\"message\":\"Request body missing Content-Length or too large\"}");
                    return;  // No buffer: handleSaveJson answers 400 if it is still reached
                }
                request->_tempObject = malloc(total + 1);
                if (!request->_tempObject) {
                    return;
                }
            }
            if (request->_tempObject && index + len <= total) {
                memcpy(static_cast<char*>(request->_tempObject) + index, data, len);
                if (index + len == total) {
                    static_cast<char*>(request->_tempObject)[total] = '\0';
                }
            }
        }
    );
    // Note: /status removed - use /api/status instead
    server->on("/logs", HTTP_GET, handleLogs);
    // /reboot and /test_crash stay GET on purpose: typed into the browser by hand.
    // Actions used only by UI buttons are POST, so a plain link, <img> or link
    // preview on another page cannot trigger them
    server->on("/reboot", HTTP_GET, handleReboot);
    server->on("/reset_stats", HTTP_POST, handleResetStats);
    server->on("/help", HTTP_GET, handleHelp);
    server->on("/success", HTTP_GET, handleSuccess);
    server->on("/crashlog_json", HTTP_GET, handleCrashLogJson);
    server->on("/clear_crashlog", HTTP_POST, handleClearCrashLog);
    server->on("/test_crash", HTTP_GET, handleTestCrash);
    server->on("/api/time", HTTP_GET, handleTimeSync);
    server->on("/config/export", HTTP_GET, handleExportConfig);
    server->on("/config/reset", HTTP_POST, handleFactoryReset);

    server->on("/config/import", HTTP_POST,
        [](AsyncWebServerRequest *request) {
            // Handle upload completion
            handleImportConfig(request);
        },
        [](AsyncWebServerRequest *request, const String& filename, size_t index, uint8_t *data, size_t len, bool final) {
            // Per-request upload state; errors are only recorded here and
            // answered once by handleImportConfig() (each send() would replace
            // the previous, still unsent response)
            ImportData* importData = static_cast<ImportData*>(request->_tempObject);

            if (index == 0 && !importData) {
                importData = static_cast<ImportData*>(calloc(1, sizeof(ImportData)));
                if (!importData) return;  // Completion reports "No file uploaded"
                request->_tempObject = importData;

                // An aborted upload never reaches the completion handler:
                // release the buffer here, the library frees the struct
                request->onDisconnect([request]() {
                    ImportData* d = static_cast<ImportData*>(request->_tempObject);
                    if (d && d->ptr) {
                        heap_caps_free(d->ptr);
                        d->ptr = nullptr;
                    }
                });

                // Try PSRAM first, fallback to internal RAM (e.g., MiniKit)
                importData->ptr = static_cast<char*>(heap_caps_malloc(MAX_IMPORT + 1, MALLOC_CAP_SPIRAM));
                if (!importData->ptr) {
                    importData->ptr = static_cast<char*>(malloc(MAX_IMPORT + 1));
                }
                if (!importData->ptr) {
                    importData->allocFailed = true;
                    return;
                }
            }

            if (!importData || !importData->ptr) return;  // Failed earlier, reported at completion

            // Strip control characters (except tab / CR / LF) and bound the size.
            // char is unsigned on Xtensa: bytes >= 0x80 (UTF-8) pass the check
            for (size_t i = 0; i < len && importData->len < MAX_IMPORT; i++) {
                char c = (char)data[i];
                if (c >= ASCII_PRINTABLE_THRESHOLD || c == '\n' || c == '\r' || c == '\t') {
                    importData->ptr[importData->len++] = c;
                }
            }

            // Hard limit check
            if (importData->len >= MAX_IMPORT) {
                heap_caps_free(importData->ptr);
                importData->ptr = nullptr;
                importData->tooLarge = true;
                return;
            }

            if (final) {
                importData->ptr[importData->len] = '\0';
                importData->complete = true;
            }
        }
    );
    server->on("/client-ip", HTTP_GET, handleClientIP);
    server->on("/sbus/set_source", HTTP_POST, handleSbusSetSource);
    server->on("/sbus/set_mode", HTTP_POST, handleSbusSetMode);
    server->on("/sbus/status", HTTP_GET, handleSbusStatus);

    // Split API endpoints for Alpine.js refactoring
    server->on("/api/config", HTTP_GET, handleApiConfig);
    server->on("/api/status", HTTP_GET, handleApiStatus);
    server->on("/api/heap", HTTP_GET, handleApiHeap);

    // Device 1 command list (see uart_commands.h). The sub-paths go first: a
    // handler for "/api/uart_cmds" also matches "/api/uart_cmds/..."
    server->on("/api/uart_cmds/export", HTTP_GET, handleUartCmdsExport);
    server->on("/api/uart_cmds/send", HTTP_POST, handleUartCmdsSend, nullptr, collectJsonBody<1024>);
    server->on("/api/uart_cmds/import", HTTP_POST, handleUartCmdsImport, nullptr, collectJsonBody<16384>);
    server->on("/api/uart_cmds", HTTP_GET, handleUartCmdsList);
    server->on("/api/rc/channels", HTTP_GET, handleRcChannels);

    // Serve static files with gzip compression
    server->on("/style.css", HTTP_GET, [](AsyncWebServerRequest *request){
        sendGzippedResponse(request, "text/css", CSS_STYLE_GZ, CSS_STYLE_GZ_LEN);
    });
    server->on("/utils.js", HTTP_GET, [](AsyncWebServerRequest *request){
        sendGzippedResponse(request, "application/javascript", JS_UTILS_GZ, JS_UTILS_GZ_LEN);
    });

    // Alpine.js libraries and app
    server->on("/lib/alpine.min.js", HTTP_GET, [](AsyncWebServerRequest *request){
        sendGzippedResponse(request, "application/javascript", JS_LIB_ALPINE_MIN_GZ, JS_LIB_ALPINE_MIN_GZ_LEN);
    });
    server->on("/lib/alpine-persist.min.js", HTTP_GET, [](AsyncWebServerRequest *request){
        sendGzippedResponse(request, "application/javascript", JS_LIB_ALPINE_PERSIST_MIN_GZ, JS_LIB_ALPINE_PERSIST_MIN_GZ_LEN);
    });
    server->on("/lib/alpine-collapse.min.js", HTTP_GET, [](AsyncWebServerRequest *request){
        sendGzippedResponse(request, "application/javascript", JS_LIB_ALPINE_COLLAPSE_MIN_GZ, JS_LIB_ALPINE_COLLAPSE_MIN_GZ_LEN);
    });
    server->on("/app.js", HTTP_GET, [](AsyncWebServerRequest *request){
        sendGzippedResponse(request, "application/javascript", JS_APP_GZ, JS_APP_GZ_LEN);
    });
    server->on("/lib/xterm.js", HTTP_GET, [](AsyncWebServerRequest *request){
        sendGzippedResponse(request, "application/javascript", JS_LIB_XTERM_GZ, JS_LIB_XTERM_GZ_LEN);
    });
    server->on("/lib/xterm.css", HTTP_GET, [](AsyncWebServerRequest *request){
        sendGzippedResponse(request, "text/css", CSS_LIB_XTERM_GZ, CSS_LIB_XTERM_GZ_LEN);
    });
    server->on("/lib/xterm-addon-fit.js", HTTP_GET, [](AsyncWebServerRequest *request){
        sendGzippedResponse(request, "application/javascript", JS_LIB_XTERM_ADDON_FIT_GZ, JS_LIB_XTERM_ADDON_FIT_GZ_LEN);
    });

    // Note: Fragments removed - all HTML now inlined in index.html for better gzip compression

    // Setup OTA update with async handlers
    server->on("/update", HTTP_POST,
        [](AsyncWebServerRequest *request) {
            handleUpdateEnd(request);
        },
        [](AsyncWebServerRequest *request, const String& filename, size_t index, uint8_t *data, size_t len, bool final) {
            handleOTA(request, filename, index, data, len, final);
        }
    );

    // Terminal WebSocket endpoint (only when Terminal protocol active)
    if (config->protocolOptimization == PROTOCOL_TERMINAL) {
        terminalWs = new AsyncWebSocket("/ws/terminal");
        terminalWs->onEvent([](AsyncWebSocket *ws, AsyncWebSocketClient *client,
                               AwsEventType type, void *arg, uint8_t *data, size_t len) {
            if (type == WS_EVT_CONNECT) {
                log_msg(LOG_INFO, "Terminal WS client #%u connected", client->id());
                // History replay disabled: sending the entire 32 KB ring buffer
                // via chained client->binary() calls saturates the AsyncWebSocket
                // mutex and triggers a spinlock assert panic under active streams.
                // New clients pick up the stream from the moment of connect via poll().
                TerminalBuffer::getInstance()->resetWsReader();
            } else if (type == WS_EVT_DISCONNECT) {
                log_msg(LOG_INFO, "Terminal WS client #%u disconnected", client->id());
            } else if (type == WS_EVT_DATA) {
                // Forward browser input to UART1 TX
                AwsFrameInfo *info = (AwsFrameInfo*)arg;
                if (info->opcode == WS_TEXT || info->opcode == WS_BINARY) {
                    Uart1TxService* txService = Uart1TxService::getInstance();
                    if (txService && len > 0) {
                        txService->enqueue(data, len);
                    }
                }
            }
        });
        server->addHandler(terminalWs);
        server->on("/terminal_clear", HTTP_POST, handleTerminalClear);
        log_msg(LOG_INFO, "Terminal WebSocket endpoint created: /ws/terminal");
    }

    // Setup not found handler for captive portal
    server->onNotFound(handleNotFound);

    // Start the server
    server->begin();
    log_msg(LOG_INFO, "Async web server started on port 80");
    webServerInitialized = true;
}

// Stop web server and free memory (WiFi Stage 2 cleanup)
void webserver_stop() {
    if (!webServerInitialized || !server) return;

    log_msg(LOG_INFO, "Stopping web server");
    if (terminalWs) {
        terminalWs->closeAll();
        terminalWs = nullptr;  // Owned by server; no more pushes after this
    }
    // Stop listening but keep the server object: open requests and WebSocket
    // clients still have TCP callbacks bound to it and its handlers, and they
    // fire later (peer close, or the network teardown that follows in
    // wifiStop). WiFi is not restarted without a reboot, so it is never reused
    server->end();
    webServerInitialized = false;
}

// Push terminal buffer data to connected WebSocket clients
// Sends a single chunk per poll to keep the AsyncWebSocket mutex critical
// section short — chained binaryAll() calls under high throughput (>~20 KB/s)
// held the spinlock past the 600 µs limit and triggered a panic assert.
// Scheduler polls fast enough (~50 Hz), so the buffer still drains.
void terminal_ws_poll() {
    if (!terminalWs) return;
    // Clean dead clients first so we never touch stale pointers via binaryAll()
    terminalWs->cleanupClients();
    if (terminalWs->count() == 0) return;

    // A full client queue would discard the chunk after it was taken from the
    // ring (gaps in the view and in binary recordings): leave the data in the
    // ring until the clients catch up; only a lag beyond the whole ring drops
    // the oldest bytes (TerminalBuffer::write)
    if (!terminalWs->availableForWriteAll()) return;

    TerminalBuffer* termBuf = TerminalBuffer::getInstance();
    size_t avail = termBuf->available();
    if (avail == 0) return;

    uint8_t buf[512];
    size_t toRead = min(avail, sizeof(buf));
    size_t got = termBuf->readNew(buf, toRead);
    if (got > 0) {
        terminalWs->binaryAll(buf, got);
    }
}

// Drop terminal ring buffer history (called from web UI clear button)
void handleTerminalClear(AsyncWebServerRequest *request) {
    TerminalBuffer::getInstance()->clear();
    request->send(200, "application/json", "{\"status\":\"ok\"}");
}

// Handle help page with gzip compression
void handleHelp(AsyncWebServerRequest *request) {
    AsyncWebServerResponse *response = request->beginResponse_P(200, "text/html", HTML_HELP_GZ, HTML_HELP_GZ_LEN);
    response->addHeader("Content-Encoding", "gzip");
    request->send(response);
}

// Handle success page for captive portal
void handleSuccess(AsyncWebServerRequest *request) {
    const char successPage[] = R"(
<!DOCTYPE html><html><head><title>Connected</title></head>
<body><h1>Successfully Connected!</h1>
<p>You can now configure your UART Bridge.</p>
<script>setTimeout(function(){window.location='/';}, 2000);</script>
</body></html>
)";
    request->send(200, "text/html", successPage);
}

// Handle not found - redirect to main page (Captive Portal)
// Redirect to mDNS hostname (.local) so browser URL shows device name
void handleNotFound(AsyncWebServerRequest *request) {
    if (!config.mdns_hostname.isEmpty()) {
        String url = "http://" + config.mdns_hostname + ".local/";
        request->redirect(url.c_str());
    } else {
        request->redirect("/");
    }
}

// Handle reboot request
void handleReboot(AsyncWebServerRequest *request) {
    log_msg(LOG_INFO, "Device reboot requested via web interface");
    request->send(200, "text/html", "<h1>Rebooting...</h1>");
    // The response goes out only after this handler returns
    scheduleReboot(1000);
}