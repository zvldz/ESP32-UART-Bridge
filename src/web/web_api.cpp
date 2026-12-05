#include "protocols/protocol_stats.h"
#include "web_api.h"
#include "web_interface.h"
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "logging.h"
#include "config.h"
#include "config_clamps.h"
#include "../device_stats.h"
#include "../uart/uartbridge.h"
#include "defines.h"
#include "crashlog.h"
#include "diagnostics.h"
#include "../heap_report.h"
#include "../leds.h"
#include "../uart_commands.h"
#include "scheduler_tasks.h"
#include "../wifi/wifi_manager.h"
#include "protocols/protocol_pipeline.h"
#include "protocols/tcp_nmea_sender.h"
#include "protocols/sbus_router.h"
#include "protocols/sbus_fast_parser.h"
#include "protocols/rc_channels.h"
#include "protocols/rc_text_format.h"
#if defined(MINIKIT_BT_ENABLED)
#include "../bluetooth/bluetooth_spp.h"
#endif
#if defined(BLE_ENABLED)
#include "../bluetooth/bluetooth_ble.h"
#endif
#include <Arduino.h>
#include <ESPAsyncWebServer.h>
#include <ArduinoJson.h>
#include "esp_wifi.h"
#include "esp_system.h"           // for esp_get_idf_version()
#include "esp_arduino_version.h"  // for ESP_ARDUINO_VERSION_STR
#include "esp_heap_caps.h"        // for PSRAM allocation


// External objects from main.cpp
extern Config config;
extern SystemState systemState;
extern BridgeMode bridgeMode;
extern SemaphoreHandle_t logMutex;
extern UartInterface* uartBridgeSerial;

// =========================================================================
// JSON Response Helpers
// =========================================================================

static void sendJsonError(AsyncWebServerRequest* req, int code, const char* msg) {
    char buf[160];
    snprintf(buf, sizeof(buf), "{\"status\":\"error\",\"message\":\"%s\"}", msg);
    req->send(code, "application/json", buf);
}

static void sendJsonOk(AsyncWebServerRequest* req, const char* msg = nullptr) {
    if (msg) {
        char buf[160];
        snprintf(buf, sizeof(buf), "{\"status\":\"ok\",\"message\":\"%s\"}", msg);
        req->send(200, "application/json", buf);
    } else {
        req->send(200, "application/json", "{\"status\":\"ok\"}");
    }
}

// =========================================================================

// Validate SBUS configuration
bool validateSbusConfig(const Config& cfg) {
    // Check if there are SBUS_IN without any SBUS_OUT
    bool hasSbusIn = (cfg.device1.role == D1_SBUS_IN ||
                      cfg.device2.role == D2_SBUS_IN ||
                      cfg.device3.role == D3_SBUS_IN ||
                      cfg.device4.role == D4_SBUS_UDP_RX);
    bool hasSbusOut = (cfg.device2.role == D2_SBUS_OUT ||
                       cfg.device2.role == D2_USB_SBUS_TEXT ||
                       cfg.device3.role == D3_SBUS_OUT ||
                       cfg.device4.role == D4_SBUS_UDP_TX
#if defined(MINIKIT_BT_ENABLED) || defined(BLE_ENABLED)
                       || cfg.device5_config.role == D5_BT_SBUS_TEXT
#endif
                       );

    if (hasSbusIn && !hasSbusOut) {
        log_msg(LOG_ERROR, "SBUS_IN devices require at least one SBUS_OUT device");
        return false;
    }

    return true;
}

// Populate JSON with static configuration (for /api/config)
static void populateApiConfig(JsonDocument& doc) {
    // System info (static)
    doc["deviceName"] = config.device_name;
    doc["version"] = config.device_version;
    doc["arduinoVersion"] = ESP_ARDUINO_VERSION_STR;
    doc["idfVersion"] = esp_get_idf_version();

    // Board identification
#if defined(BOARD_ESP32_S3_SUPER_MINI)
    doc["boardType"] = "s3supermini";
    doc["usbHostSupported"] = false;
#elif defined(BOARD_XIAO_ESP32_S3)
    doc["boardType"] = "xiao";
    doc["usbHostSupported"] = true;
#elif defined(BOARD_MINIKIT_ESP32)
    #if defined(MINIKIT_BT_ENABLED)
        doc["boardType"] = "minikit_bt";
        doc["btSupported"] = true;
    #elif defined(BLE_ENABLED)
        doc["boardType"] = "minikit_ble";
        doc["bleSupported"] = true;
    #else
        doc["boardType"] = "minikit";
        doc["btSupported"] = false;
    #endif
    doc["usbHostSupported"] = false;
    doc["uart2Available"] = false;
#elif defined(BOARD_ESP32_S3_ZERO)
    #if defined(BLE_ENABLED)
        doc["boardType"] = "s3zero_ble";
        doc["bleSupported"] = true;
    #else
        doc["boardType"] = "s3zero";
        doc["bleSupported"] = false;
    #endif
    doc["usbHostSupported"] = true;
#else
    doc["boardType"] = "s3zero";
    doc["usbHostSupported"] = true;
#endif

    // Display name of a custom board env; boardType above keeps driving the UI logic
#ifdef CUSTOM_BOARD_NAME
    doc["boardName"] = CUSTOM_BOARD_NAME;
#endif

    // UART pins the firmware is built with (custom board envs may override them)
    JsonObject pins = doc["pins"].to<JsonObject>();
    pins["d1Rx"] = UART_RX_PIN;
    pins["d1Tx"] = UART_TX_PIN;
    pins["d2Rx"] = DEVICE2_UART_RX_PIN;
    pins["d2Tx"] = DEVICE2_UART_TX_PIN;
    pins["d3Rx"] = DEVICE3_UART_RX_PIN;
    pins["d3Tx"] = DEVICE3_UART_TX_PIN;

    // Feature flags
#ifdef SBUS_MAVLINK_SUPPORT
    doc["sbusMavlinkEnabled"] = true;
#else
    doc["sbusMavlinkEnabled"] = false;
#endif

    // OTA replaces only the app: a device first flashed with the old 4 MB
    // layout keeps its 1600 KB slots until it is reflashed over USB
    const esp_partition_t* running = esp_ota_get_running_partition();
    doc["oldFlashLayout"] = running && running->size == 0x190000;

    // UART configuration
    doc["baudrate"] = config.baudrate;
    doc["databits"] = atoi(word_length_to_string(config.databits));
    doc["parity"] = parity_to_string(config.parity);
    doc["stopbits"] = atoi(stop_bits_to_string(config.stopbits));
    doc["flowcontrol"] = config.flowcontrol;
    doc["uart1InvertRx"] = config.uart1InvertRx;
    doc["uart1InvertTx"] = config.uart1InvertTx;
    doc["ledSwapRG"] = config.ledSwapRG;
    doc["gnssJammingLed"] = config.gnssJammingLed;
    doc["uartCmdsCard"] = config.uartCmdsCard;
#if defined(LED_TYPE_SINGLE_COLOR)
    doc["rgbLed"] = false;
#else
    doc["rgbLed"] = true;
#endif

    // WiFi configuration
    doc["ssid"] = config.ssid;
    doc["password"] = config.password;
    doc["wifiApMode"] = (int)config.wifi_ap_mode;  // 0=Disabled, 1=Temporary, 2=Always On
    doc["wifiMode"] = config.wifi_mode;
    doc["wifiTxPower"] = config.wifi_tx_power;
    doc["wifiApChannel"] = config.wifi_ap_channel;
    doc["mdnsHostname"] = config.mdns_hostname;

    // Default hostname from MAC (always the same for this device)
    uint8_t mac[6];
    esp_wifi_get_mac(WIFI_IF_STA, mac);
    char defaultHostname[20];
    snprintf(defaultHostname, sizeof(defaultHostname), "ESP-Bridge-%02x%02x", mac[4], mac[5]);
    doc["defaultHostname"] = defaultHostname;

    // WiFi networks array
    JsonArray networks = doc["wifiNetworks"].to<JsonArray>();
    for (int i = 0; i < MAX_WIFI_NETWORKS; i++) {
        JsonObject net = networks.add<JsonObject>();
        net["ssid"] = config.wifi_networks[i].ssid;
        net["password"] = config.wifi_networks[i].password;
        net["hidden"] = config.wifi_networks[i].hidden;
    }

    // USB mode
    doc["usbMode"] = config.usb_mode == USB_MODE_HOST ? "host" : "device";

    // Device roles
    doc["device1Role"] = String(config.device1.role);
    doc["device2Role"] = String(config.device2.role);
    doc["device3Role"] = String(config.device3.role);
    doc["device4Role"] = String(config.device4.role);

    // Device role names (for display)
    doc["device1RoleName"] = getDevice1RoleName(config.device1.role);
    doc["device2RoleName"] = getDevice2RoleName(config.device2.role);
    doc["device3RoleName"] = getDevice3RoleName(config.device3.role);
    doc["device4RoleName"] = getDevice4RoleName(config.device4.role);

#if defined(MINIKIT_BT_ENABLED) || defined(BLE_ENABLED)
    doc["device5Role"] = String(config.device5_config.role);
    doc["device5RoleName"] = getDevice5RoleName(config.device5_config.role);
    doc["btSendRate"] = config.device5_config.btSendRate;
#endif

    // Device 4 configuration
    doc["device4TargetIp"] = config.device4_config.target_ip;
    doc["device4Port"] = config.device4_config.port;
    doc["device4AutoBroadcast"] = config.device4_config.auto_broadcast;
    doc["device4UdpTimeout"] = config.device4_config.udpSourceTimeout;
    doc["device4OutRate"] = config.device4_config.udpSendRate;

    // SBUS output format and rate options
    doc["device2SbusFormat"] = config.device2.sbusOutputFormat;
    doc["device2OutRate"] = config.device2.outRate;
    doc["device3SbusFormat"] = config.device3.sbusOutputFormat;
    doc["device3OutRate"] = config.device3.outRate;
    doc["device4SbusFormat"] = config.device4_config.sbusOutputFormat;

    // CRSF text filters
    doc["device2CrsfFilter"] = config.device2.crsfFilter;
    doc["device4CrsfFilter"] = config.device4_config.crsfFilter;
#if defined(MINIKIT_BT_ENABLED) || defined(BLE_ENABLED)
    doc["device5CrsfFilter"] = config.device5_config.crsfFilter;
#endif

    // Log levels
    doc["logLevelWeb"] = (int)config.log_level_web;
    doc["logLevelUart"] = (int)config.log_level_uart;
    doc["logLevelNetwork"] = (int)config.log_level_network;

    // Protocol optimization
    doc["protocolOptimization"] = config.protocolOptimization;
    doc["udpBatchingEnabled"] = config.udpBatchingEnabled;
    doc["mavlinkRouting"] = config.mavlinkRouting;
    doc["nmeaUsbInputFilter"] = config.nmeaUsbInputFilter;
    doc["nmeaTcpInputFilter"] = config.nmeaTcpInputFilter;
    doc["sbusTimingKeeper"] = config.sbusTimingKeeper;
    doc["rcTextFormat"] = config.rcTextFormat;

    // Log display count
    doc["logDisplayCount"] = LOG_DISPLAY_COUNT;
}

// Populate JSON with runtime status (for /api/status)
static void populateApiStatus(JsonDocument& doc) {
    // Runtime system info
    doc["uptime"] = (millis() - g_deviceStats.systemStartTime.load(std::memory_order_relaxed)) / MS_TO_SECONDS;
    doc["freeRam"] = ESP.getFreeHeap();
    doc["crashCount"] = crashlog_get_total();

    // WiFi client status
    if (config.wifi_mode == BRIDGE_WIFI_MODE_CLIENT) {
        doc["wifiClientConnected"] = systemState.wifiClientConnected;
        if (systemState.wifiClientConnected) {
            doc["connectedSSID"] = wifiGetConnectedSSID();
            doc["ipAddress"] = wifiGetIP();
            doc["rssiPercent"] = rssiToPercent(wifiGetRSSI());
        }
    }
    doc["tempNetworkMode"] = systemState.isTemporaryNetwork;

    // Actual radio mode: a quick reset / button press can start an AP while the
    // saved config says Client, so the UI must not rely on config.wifi_mode alone
    wifi_mode_t radioMode = WIFI_MODE_NULL;
    esp_wifi_get_mode(&radioMode);
    doc["apActive"] = (radioMode == WIFI_MODE_AP || radioMode == WIFI_MODE_APSTA);

#if defined(MINIKIT_BT_ENABLED)
    // BT SPP runtime status
    doc["btInitialized"] = (bluetoothSPP != nullptr);
    doc["btConnected"] = (bluetoothSPP != nullptr && bluetoothSPP->isConnected());
#endif
#if defined(BLE_ENABLED)
    // BLE runtime status
    doc["btInitialized"] = (bluetoothBLE != nullptr);
    doc["btConnected"] = (bluetoothBLE != nullptr && bluetoothBLE->isConnected());
#endif

    // UART configuration string (show actual hardware settings for fixed-rate protocols)
    char uartConfigBuf[32];
    if (config.device1.role == D1_SBUS_IN) {
        snprintf(uartConfigBuf, sizeof(uartConfigBuf), "100000 baud, 8E2");
    } else if (config.device1.role == D1_CRSF_IN) {
        snprintf(uartConfigBuf, sizeof(uartConfigBuf), "420000 baud, 8N1");
    } else {
        snprintf(uartConfigBuf, sizeof(uartConfigBuf), "%d baud, %s%c%s",
                 config.baudrate,
                 word_length_to_string(config.databits),
                 parity_to_string(config.parity)[0],
                 stop_bits_to_string(config.stopbits));
    }
    doc["uartConfig"] = uartConfigBuf;

    // Flow control status
    if (uartBridgeSerial) {
        doc["flowControl"] = uartBridgeSerial->getFlowControlStatus();
    } else {
        doc["flowControl"] = "Not initialized";
    }

    // Device roles (for conditional display in UI)
    doc["device2Role"] = String(config.device2.role);
    doc["device3Role"] = String(config.device3.role);
    doc["device4Role"] = String(config.device4.role);
#if defined(MINIKIT_BT_ENABLED) || defined(BLE_ENABLED)
    doc["device5Role"] = String(config.device5_config.role);
#endif

    // Device role names (for labels in Device Statistics)
    doc["device1RoleName"] = getDevice1RoleName(config.device1.role);
    doc["device2RoleName"] = getDevice2RoleName(config.device2.role);
    doc["device3RoleName"] = getDevice3RoleName(config.device3.role);
    doc["device4RoleName"] = getDevice4RoleName(config.device4.role);
#if defined(MINIKIT_BT_ENABLED) || defined(BLE_ENABLED)
    doc["device5RoleName"] = getDevice5RoleName(config.device5_config.role);
#endif

    // Device statistics
    doc["device1Rx"] = g_deviceStats.device1.rxBytes.load(std::memory_order_relaxed);
    doc["device1Tx"] = g_deviceStats.device1.txBytes.load(std::memory_order_relaxed);
    doc["device2Rx"] = g_deviceStats.device2.rxBytes.load(std::memory_order_relaxed);
    doc["device2Tx"] = g_deviceStats.device2.txBytes.load(std::memory_order_relaxed);
    doc["device3Rx"] = g_deviceStats.device3.rxBytes.load(std::memory_order_relaxed);
    doc["device3Tx"] = g_deviceStats.device3.txBytes.load(std::memory_order_relaxed);

    // Device4 statistics
    if (config.device4.role != D4_NONE && systemState.networkActive) {
        doc["device4TxBytes"] = g_deviceStats.device4.txBytes.load(std::memory_order_relaxed);
        doc["device4TxPackets"] = g_deviceStats.device4.txPackets.load(std::memory_order_relaxed);
        doc["device4RxBytes"] = g_deviceStats.device4.rxBytes.load(std::memory_order_relaxed);
        doc["device4RxPackets"] = g_deviceStats.device4.rxPackets.load(std::memory_order_relaxed);
        if (config.device4.role == D4_NMEA_TCP) {
            extern TcpNmeaSender* g_tcpNmeaSender;
            doc["device4TcpClients"] = g_tcpNmeaSender ? (int)g_tcpNmeaSender->getClientCount() : 0;
        }
    }

    // GNSS jamming status (Quectel $PQTMJAMMINGSTATUS): -1 none / stale, 0 unknown,
    // 1 OK, 2 warning, 3 critical
    if (config.gnssJammingLed && config.protocolOptimization == PROTOCOL_NMEA) {
        doc["gnssJamming"] = led_get_jamming_status();
    }

#if defined(MINIKIT_BT_ENABLED) || defined(BLE_ENABLED)
    // Device5 statistics (Bluetooth)
    if (config.device5_config.role != D5_NONE) {
        doc["device5TxBytes"] = g_deviceStats.device5.txBytes.load(std::memory_order_relaxed);
        doc["device5RxBytes"] = g_deviceStats.device5.rxBytes.load(std::memory_order_relaxed);
    }
#endif

    // Total traffic
    unsigned long totalTraffic =
        g_deviceStats.device1.rxBytes.load(std::memory_order_relaxed) +
        g_deviceStats.device1.txBytes.load(std::memory_order_relaxed) +
        g_deviceStats.device2.rxBytes.load(std::memory_order_relaxed) +
        g_deviceStats.device2.txBytes.load(std::memory_order_relaxed) +
        g_deviceStats.device3.rxBytes.load(std::memory_order_relaxed) +
        g_deviceStats.device3.txBytes.load(std::memory_order_relaxed);
    doc["totalTraffic"] = totalTraffic;

    // Last activity
    unsigned long lastActivity = g_deviceStats.lastGlobalActivity.load(std::memory_order_relaxed);
    if (lastActivity == 0) {
        doc["lastActivity"] = "Never";
    } else {
        char activityBuf[32];
        snprintf(activityBuf, sizeof(activityBuf), "%lu seconds ago",
                 (millis() - lastActivity) / MS_TO_SECONDS);
        doc["lastActivity"] = activityBuf;
    }

    // UDP batching setting
    doc["udpBatchingEnabled"] = config.udpBatchingEnabled;

    // Protocol statistics
    BridgeContext* ctx = getBridgeContext();
    if (ctx && ctx->protocolPipeline) {
        ctx->protocolPipeline->appendStatsToJson(doc);
    }
}

// Helper function to populate JsonDocument with logs data
static void populateLogsJson(JsonDocument& doc) {
    JsonArray logs = doc["logs"].to<JsonArray>();

    String logBuffer[LOG_DISPLAY_COUNT];
    int actualCount = 0;
    logging_get_recent_logs(logBuffer, LOG_DISPLAY_COUNT, &actualCount);

    for (int i = 0; i < actualCount; i++) {
        logs.add(logBuffer[i]);
    }
}

void writeLogsJson(Print& output) {
    JsonDocument doc;
    populateLogsJson(doc);
    serializeJson(doc, output);
}

// Handle /api/config - static configuration (loaded once on page load)
void handleApiConfig(AsyncWebServerRequest *request) {
    JsonDocument doc;
    populateApiConfig(doc);

    auto* res = request->beginResponseStream("application/json");
    res->addHeader("Connection", "close");
    serializeJson(doc, *res);
    request->send(res);
}

// Handle /api/status - runtime status (polled periodically)
void handleApiStatus(AsyncWebServerRequest *request) {
    // Reset WiFi auto-disable timer on web activity - only while the device runs
    // as a client: in AP mode (also a temporary AP forced from a saved Client
    // config) a connected AP client holds the window instead
    wifi_mode_t runningMode;
    if (esp_wifi_get_mode(&runningMode) == ESP_OK && runningMode == WIFI_MODE_STA) {
        resetWiFiTimeout();
    }

    JsonDocument doc;
    populateApiStatus(doc);

    auto* res = request->beginResponseStream("application/json");
    res->addHeader("Connection", "close");
    serializeJson(doc, *res);
    request->send(res);
}

// Handle /api/heap - boot-stage heap checkpoints, current heap, task stacks
void handleApiHeap(AsyncWebServerRequest *request) {
    JsonDocument doc;
    heapReportToJson(doc);

    auto* res = request->beginResponseStream("application/json");
    res->addHeader("Connection", "close");
    serializeJson(doc, *res);
    request->send(res);
}

// JSON {status, message} with the message escaped (import errors quote keys)
static void sendJsonResult(AsyncWebServerRequest* req, int code, const String& msg) {
    JsonDocument doc;
    doc["status"] = code == 200 ? "ok" : "error";
    doc["message"] = msg;
    String out;
    serializeJson(doc, out);
    req->send(code, "application/json", out);
}

// GET /api/uart_cmds - Device 1 command list as the file stores it, and how
// long ago the after-connect commands were last sent (-1 = never)
void handleUartCmdsList(AsyncWebServerRequest *request) {
    JsonDocument doc;
    UartCommands::toJson(doc["uart_commands"].to<JsonArray>());
    uint32_t last = UartCommands::lastAutoSendMs();
    doc["lastAutoSecAgo"] = last ? (int32_t)((millis() - last) / 1000) : -1;

    auto* res = request->beginResponseStream("application/json");
    res->addHeader("Connection", "close");
    serializeJson(doc, *res);
    request->send(res);
}

// GET /api/uart_cmds/export - the command list as a file
void handleUartCmdsExport(AsyncWebServerRequest *request) {
    JsonDocument doc;
    UartCommands::toJson(doc["uart_commands"].to<JsonArray>());

    char disposition[128];
    snprintf(disposition, sizeof(disposition), "attachment; filename=\"%s-uart-commands.json\"",
             config.mdns_hostname.c_str());
    auto* res = request->beginResponseStream("application/json");
    res->addHeader("Content-Disposition", disposition);
    res->addHeader("Connection", "close");
    serializeJsonPretty(doc, *res);
    request->send(res);
}

// POST /api/uart_cmds/send {"index": n} (list position) or {"cmd": "..."}
void handleUartCmdsSend(AsyncWebServerRequest *request) {
    const char* body = static_cast<const char*>(request->_tempObject);
    JsonDocument doc;
    if (!body || deserializeJson(doc, body)) {
        sendJsonResult(request, 400, "Invalid request");
        return;
    }
    bool sent;
    if (doc["index"].is<int>()) {
        int index = doc["index"];
        sent = index >= 0 && UartCommands::sendIndex((size_t)index);
    } else if (doc["cmd"].is<const char*>()) {
        sent = UartCommands::sendText(doc["cmd"]);
    } else {
        sendJsonResult(request, 400, "index or cmd required");
        return;
    }
    if (!sent) {
        sendJsonResult(request, 409, "Not sent: unknown or invalid command, or Device 1 is not a UART bridge");
        return;
    }
    sendJsonResult(request, 200, "Sent");
}

// POST /api/uart_cmds/import[?mode=append] - body: the command file
// ({"uart_commands":[...]} or a bare array; a full config export works too).
// Replaces the list, or with mode=append adds the commands after it
void handleUartCmdsImport(AsyncWebServerRequest *request) {
    const char* body = static_cast<const char*>(request->_tempObject);
    if (!body) {
        sendJsonResult(request, 400, "No file content");
        return;
    }
    bool append = request->hasParam("mode") && request->getParam("mode")->value() == "append";
    String err;
    if (!UartCommands::importJson(body, strlen(body), append, err)) {
        sendJsonResult(request, 400, err);
        return;
    }
    sendJsonResult(request, 200, String(append ? "Commands added, " : "Commands imported, ") +
                                     String((unsigned)UartCommands::count()) + " in the list");
}

// Handle logs request
void handleLogs(AsyncWebServerRequest *request) {
    // Stream JSON response to avoid large String allocation
    auto* res = request->beginResponseStream("application/json");
    res->addHeader("Connection", "close");

    writeLogsJson(*res);
    request->send(res);
}

// Handle save configuration (JSON body)
void handleSaveJson(AsyncWebServerRequest *request) {
    log_msg(LOG_INFO, "Saving new configuration (JSON)...");

    // Get JSON body from _tempObject
    if (!request->_tempObject) {
        sendJsonError(request, 400, "No JSON body received");
        return;
    }

    const char* jsonBody = static_cast<const char*>(request->_tempObject);

    // Parse JSON
    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, jsonBody);

    // Free the buffer
    free(request->_tempObject);
    request->_tempObject = nullptr;

    if (error) {
        log_msg(LOG_ERROR, "JSON parse error: %s", error.c_str());
        sendJsonError(request, 400, "Invalid JSON");
        return;
    }

    // Apply the request to a copy: validation below may still reject it, and
    // the live config must stay untouched either way - other tasks read it
    // concurrently and reassigning its String members frees buffers under
    // them. The copy is written to flash; the device loads it on the reboot.
    Config cfg = config;
    bool configChanged = false;
    bool wifiNetworksChanged = false;

    // UART settings
    if (doc.containsKey("baudrate")) {
        // A non-number (e.g. garbage in the custom field -> null) would read as 0
        uint32_t newBaud = doc["baudrate"].is<uint32_t>() ? doc["baudrate"].as<uint32_t>() : 0;
        if (newBaud < UART_BAUDRATE_MIN || newBaud > UART_BAUDRATE_MAX) {
            sendJsonError(request, 400, "Invalid baudrate");
            return;
        }
        if (newBaud != cfg.baudrate) {
            cfg.baudrate = newBaud;
            configChanged = true;
            log_msg(LOG_INFO, "UART baudrate: %u", cfg.baudrate);
        }
    }

    if (doc.containsKey("databits")) {
        uart_word_length_t newWordLength = string_to_word_length(doc["databits"]);
        if (newWordLength != cfg.databits) {
            cfg.databits = newWordLength;
            configChanged = true;
            log_msg(LOG_INFO, "UART data bits: %d", (int)doc["databits"]);
        }
    }

    // String fields: a non-string value would convert to a null const char*
    if (doc["parity"].is<const char*>()) {
        const char* parityStr = doc["parity"];
        uart_parity_t newParity = string_to_parity(parityStr);
        if (newParity != cfg.parity) {
            cfg.parity = newParity;
            configChanged = true;
            log_msg(LOG_INFO, "UART parity: %s", parityStr);
        }
    }

    if (doc.containsKey("stopbits")) {
        uart_stop_bits_t newStopBits = string_to_stop_bits(doc["stopbits"]);
        if (newStopBits != cfg.stopbits) {
            cfg.stopbits = newStopBits;
            configChanged = true;
            log_msg(LOG_INFO, "UART stop bits: %d", (int)doc["stopbits"]);
        }
    }

    if (doc.containsKey("flowcontrol")) {
        bool newFlowcontrol = doc["flowcontrol"];
        if (newFlowcontrol != cfg.flowcontrol) {
            cfg.flowcontrol = newFlowcontrol;
            configChanged = true;
            log_msg(LOG_INFO, "Flow control %s", newFlowcontrol ? "enabled" : "disabled");
        }
    }

    if (doc.containsKey("uart1InvertRx")) {
        bool newInvert = doc["uart1InvertRx"];
        if (newInvert != cfg.uart1InvertRx) {
            cfg.uart1InvertRx = newInvert;
            configChanged = true;
            log_msg(LOG_INFO, "UART1 RX inversion %s", newInvert ? "enabled" : "disabled");
        }
    }

    if (doc.containsKey("uart1InvertTx")) {
        bool newInvert = doc["uart1InvertTx"];
        if (newInvert != cfg.uart1InvertTx) {
            cfg.uart1InvertTx = newInvert;
            configChanged = true;
            log_msg(LOG_INFO, "UART1 TX inversion %s", newInvert ? "enabled" : "disabled");
        }
    }

    if (doc.containsKey("ledSwapRG")) {
        bool newSwap = doc["ledSwapRG"];
        if (newSwap != cfg.ledSwapRG) {
            cfg.ledSwapRG = newSwap;
            configChanged = true;
            log_msg(LOG_INFO, "LED red/green swap %s", newSwap ? "enabled" : "disabled");
        }
    }

    if (doc.containsKey("gnssJammingLed")) {
        bool newJam = doc["gnssJammingLed"];
        if (newJam != cfg.gnssJammingLed) {
            cfg.gnssJammingLed = newJam;
            configChanged = true;
            log_msg(LOG_INFO, "GNSS jamming LED %s", newJam ? "enabled" : "disabled");
        }
    }

    if (doc.containsKey("uartCmdsCard")) {
        bool newCard = doc["uartCmdsCard"];
        if (newCard != cfg.uartCmdsCard) {
            cfg.uartCmdsCard = newCard;
            configChanged = true;
            log_msg(LOG_INFO, "Device 1 command card %s", newCard ? "enabled" : "disabled");
        }
    }

    // USB mode
    if (doc.containsKey("usbmode")) {
        String mode = doc["usbmode"].as<String>();
        UsbMode newMode = USB_MODE_DEVICE;

        #if defined(BOARD_ESP32_S3_SUPER_MINI) || defined(BOARD_MINIKIT_ESP32)
        if (mode == "host") {
            log_msg(LOG_WARNING, "USB Host mode not supported on this board");
            newMode = USB_MODE_DEVICE;
        }
        #else
        if (mode == "host") {
            newMode = USB_MODE_HOST;
        }
        #endif

        if (newMode != cfg.usb_mode) {
            cfg.usb_mode = newMode;
            configChanged = true;
            log_msg(LOG_INFO, "USB mode: %s", newMode == USB_MODE_HOST ? "host" : "device");
        }
    }

    // Device roles
    if (doc.containsKey("device1_role")) {
        int role = doc["device1_role"];
        if (role >= D1_UART1 && role <= D1_CRSF_IN && role != cfg.device1.role) {
            cfg.device1.role = role;
            configChanged = true;
            log_msg(LOG_INFO, "Device 1 role: %d", role);
        }
    }

    if (doc.containsKey("device2_role")) {
        int role = doc["device2_role"];
#ifdef DEVICE2_UART_NOT_AVAILABLE
        // No Device 2 UART pins on this board (MiniKit: GPIO8/9 are SPI flash)
        if (role == D2_UART2 || role == D2_SBUS_IN || role == D2_SBUS_OUT) {
            sendJsonError(request, 400, "Device 2 UART roles are not available on this board");
            return;
        }
#endif
        if (role >= D2_NONE && role <= D2_USB_CRSF_BRIDGE && role != cfg.device2.role) {
            cfg.device2.role = role;
            configChanged = true;
            log_msg(LOG_INFO, "Device 2 role: %d", role);
        }
    }

    if (doc.containsKey("device2_out_rate")) {
        int rate = doc["device2_out_rate"];
        if (rate >= 10 && rate <= 70 && rate != cfg.device2.outRate) {
            cfg.device2.outRate = rate;
            configChanged = true;
            log_msg(LOG_INFO, "Device 2 output rate: %d Hz", rate);
        }
    }

    if (doc.containsKey("device2_crsf_filter")) {
        uint8_t filter = doc["device2_crsf_filter"];
        if ((filter & ~CRSF_FILTER_ALL) == 0 && filter != cfg.device2.crsfFilter) {
            cfg.device2.crsfFilter = filter;
            configChanged = true;
            log_msg(LOG_INFO, "Device 2 CRSF filter: 0x%02X", filter);
        }
    }

    if (doc.containsKey("device2_sbus_format")) {
        uint8_t fmt = doc["device2_sbus_format"];
        if (fmt <= 2 && fmt != cfg.device2.sbusOutputFormat) {
            cfg.device2.sbusOutputFormat = fmt;
            configChanged = true;
            log_msg(LOG_INFO, "Device 2 SBUS format: %d", fmt);
        }
    }

    if (doc.containsKey("device3_role")) {
        int role = doc["device3_role"];
        if (role >= D3_NONE && role <= D3_CRSF_BRIDGE && role != cfg.device3.role) {
            cfg.device3.role = role;
            configChanged = true;
            log_msg(LOG_INFO, "Device 3 role: %d", role);
        }
    }

    if (doc.containsKey("device3_sbus_format")) {
        uint8_t fmt = doc["device3_sbus_format"];
        if (fmt <= 2 && fmt != cfg.device3.sbusOutputFormat) {
            cfg.device3.sbusOutputFormat = fmt;
            configChanged = true;
            log_msg(LOG_INFO, "Device 3 SBUS format: %d", fmt);
        }
    }

    if (doc.containsKey("device3_out_rate")) {
        int rate = doc["device3_out_rate"];
        if (rate >= 10 && rate <= 70 && rate != cfg.device3.outRate) {
            cfg.device3.outRate = rate;
            configChanged = true;
            log_msg(LOG_INFO, "Device 3 output rate: %d Hz", rate);
        }
    }

    if (doc.containsKey("device4_role")) {
        int role = doc["device4_role"];
        if (role >= D4_NONE && role <= D4_NMEA_TCP && role != cfg.device4.role) {
            cfg.device4.role = role;
            configChanged = true;
            log_msg(LOG_INFO, "Device 4 role: %d", role);
        }
    }

    if (doc.containsKey("device4_sbus_format")) {
        uint8_t fmt = doc["device4_sbus_format"];
        if (fmt <= 2 && fmt != cfg.device4_config.sbusOutputFormat) {
            cfg.device4_config.sbusOutputFormat = fmt;
            configChanged = true;
            log_msg(LOG_INFO, "Device 4 SBUS format: %d", fmt);
        }
    }

    // Device 4 network config
    if (doc["device4_target_ip"].is<const char*>()) {
        const char* ip = doc["device4_target_ip"];
        if (strcmp(ip, cfg.device4_config.target_ip) != 0) {
            strncpy(cfg.device4_config.target_ip, ip, IP_BUFFER_SIZE);
            cfg.device4_config.target_ip[IP_BUFFER_SIZE] = '\0';
            configChanged = true;
            log_msg(LOG_INFO, "Device 4 target IP: %s", ip);
        }
    }

    // Sent even while Device 4 is disabled (an empty field arrives as null):
    // only a number out of range is an error, a non-number keeps the port
    if (doc["device4_port"].is<int>()) {
        int port = doc["device4_port"];
        if (port < 1 || port > 65535) {
            sendJsonError(request, 400, "Invalid UDP port (1-65535)");
            return;
        }
        if (port != cfg.device4_config.port) {
            cfg.device4_config.port = port;
            configChanged = true;
            log_msg(LOG_INFO, "Device 4 port: %u", port);
        }
    }

    if (doc.containsKey("device4_auto_broadcast")) {
        bool newVal = doc["device4_auto_broadcast"];
        if (newVal != cfg.device4_config.auto_broadcast) {
            cfg.device4_config.auto_broadcast = newVal;
            configChanged = true;
            log_msg(LOG_INFO, "Device 4 auto broadcast: %s", newVal ? "enabled" : "disabled");
        }
    }

    if (doc.containsKey("device4_udp_timeout")) {
        uint16_t timeout = doc["device4_udp_timeout"];
        if (timeout >= 100 && timeout <= 5000 && timeout != cfg.device4_config.udpSourceTimeout) {
            cfg.device4_config.udpSourceTimeout = timeout;
            configChanged = true;
            log_msg(LOG_INFO, "Device 4 UDP timeout: %u ms", timeout);
        }
    }

    if (doc.containsKey("device4_out_rate")) {
        uint8_t rate = doc["device4_out_rate"];
        if (rate >= 10 && rate <= 70 && rate != cfg.device4_config.udpSendRate) {
            cfg.device4_config.udpSendRate = rate;
            configChanged = true;
            log_msg(LOG_INFO, "Device 4 send rate: %u Hz", rate);
        }
    }

    if (doc.containsKey("device4_crsf_filter")) {
        uint8_t filter = doc["device4_crsf_filter"];
        if ((filter & ~CRSF_FILTER_ALL) == 0 && filter != cfg.device4_config.crsfFilter) {
            cfg.device4_config.crsfFilter = filter;
            configChanged = true;
            log_msg(LOG_INFO, "Device 4 CRSF filter: 0x%02X", filter);
        }
    }

#if defined(MINIKIT_BT_ENABLED) || defined(BLE_ENABLED)
    if (doc.containsKey("device5_role")) {
        int role = doc["device5_role"];
        if (role >= D5_NONE && role <= D5_BT_CRSF_TEXT && role != cfg.device5_config.role) {
            cfg.device5_config.role = role;
            configChanged = true;
            log_msg(LOG_INFO, "Device 5 role: %d", role);
        }
    }

    if (doc.containsKey("bt_send_rate")) {
        int rate = doc["bt_send_rate"];
        if (rate >= 10 && rate <= 70 && rate != cfg.device5_config.btSendRate) {
            cfg.device5_config.btSendRate = rate;
            configChanged = true;
            log_msg(LOG_INFO, "BT send rate: %d Hz", rate);
        }
    }

    if (doc.containsKey("device5_crsf_filter")) {
        uint8_t filter = doc["device5_crsf_filter"];
        if ((filter & ~CRSF_FILTER_ALL) == 0 && filter != cfg.device5_config.crsfFilter) {
            cfg.device5_config.crsfFilter = filter;
            configChanged = true;
            log_msg(LOG_INFO, "Device 5 CRSF filter: 0x%02X", filter);
        }
    }
#endif

    // Validate SBUS configuration
    if (!validateSbusConfig(cfg)) {
        sendJsonError(request, 400, "Invalid SBUS configuration. Check device roles.");
        return;
    }

    // Log levels
    if (doc.containsKey("log_level_web")) {
        int level = doc["log_level_web"];
        if (level >= LOG_OFF && level <= LOG_DEBUG && level != cfg.log_level_web) {
            cfg.log_level_web = (LogLevel)level;
            configChanged = true;
            log_msg(LOG_INFO, "Web log level: %s", getLogLevelName((LogLevel)level));
        }
    }

    if (doc.containsKey("log_level_uart")) {
        int level = doc["log_level_uart"];
        if (level >= LOG_OFF && level <= LOG_DEBUG && level != cfg.log_level_uart) {
            cfg.log_level_uart = (LogLevel)level;
            configChanged = true;
            log_msg(LOG_INFO, "UART log level: %s", getLogLevelName((LogLevel)level));
        }
    }

    if (doc.containsKey("log_level_network")) {
        int level = doc["log_level_network"];
        if (level >= LOG_OFF && level <= LOG_DEBUG && level != cfg.log_level_network) {
            cfg.log_level_network = (LogLevel)level;
            configChanged = true;
            log_msg(LOG_INFO, "Network log level: %s", getLogLevelName((LogLevel)level));
        }
    }

    // Protocol optimization
    if (doc.containsKey("protocol_optimization")) {
        int newProtocol = doc["protocol_optimization"] | -1;
        if (newProtocol < PROTOCOL_RAW || newProtocol > PROTOCOL_NMEA) {
            sendJsonError(request, 400, "Invalid protocol optimization");
            return;
        }
        if (newProtocol != cfg.protocolOptimization) {
            cfg.protocolOptimization = newProtocol;
            configChanged = true;
            log_msg(LOG_INFO, "Protocol optimization: %d", newProtocol);
            // Takes effect after the reboot this save schedules: the pipeline
            // is rebuilt at boot from the saved cfg. It must NOT be swapped
            // here - this runs on async_tcp while uartBridgeTask executes the
            // pipeline and senderTask holds its own copy of the pointer
        }
    }

    if (doc.containsKey("udp_batching")) {
        bool newVal = doc["udp_batching"];
        if (newVal != cfg.udpBatchingEnabled) {
            cfg.udpBatchingEnabled = newVal;
            configChanged = true;
            log_msg(LOG_INFO, "UDP batching: %s", newVal ? "enabled" : "disabled");
        }
    }

    if (doc.containsKey("mavlink_routing")) {
        bool newVal = doc["mavlink_routing"];
        if (newVal != cfg.mavlinkRouting) {
            cfg.mavlinkRouting = newVal;
            configChanged = true;
            log_msg(LOG_INFO, "MAVLink routing: %s", newVal ? "enabled" : "disabled");
        }
    }

    if (doc.containsKey("nmea_usb_filter")) {
        bool newVal = doc["nmea_usb_filter"];
        if (newVal != cfg.nmeaUsbInputFilter) {
            cfg.nmeaUsbInputFilter = newVal;
            configChanged = true;
            log_msg(LOG_INFO, "NMEA USB input filter: %s", newVal ? "enabled" : "disabled");
        }
    }

    if (doc.containsKey("nmea_tcp_filter")) {
        bool newVal = doc["nmea_tcp_filter"];
        if (newVal != cfg.nmeaTcpInputFilter) {
            cfg.nmeaTcpInputFilter = newVal;
            configChanged = true;
            log_msg(LOG_INFO, "NMEA TCP input filter: %s", newVal ? "enabled" : "disabled");
        }
    }

    if (doc.containsKey("sbus_timing_keeper")) {
        bool newVal = doc["sbus_timing_keeper"];
        if (newVal != cfg.sbusTimingKeeper) {
            cfg.sbusTimingKeeper = newVal;
            configChanged = true;
            log_msg(LOG_INFO, "SBUS Timing Keeper: %s", newVal ? "enabled" : "disabled");
        }
    }

    if (doc.containsKey("rc_text_format")) {
        int newFormat = doc["rc_text_format"] | -1;
        if (newFormat < RC_TEXT_ESP_BRIDGE || newFormat > RC_TEXT_FORMAT_MAX) {
            sendJsonError(request, 400, "Invalid RC text format");
            return;
        }
        if (newFormat != cfg.rcTextFormat) {
            cfg.rcTextFormat = newFormat;
            configChanged = true;
            log_msg(LOG_INFO, "RC text format: %s", newFormat == RC_TEXT_R2D2 ? "R2D2" : "ESP-Bridge");
        }
    }

    // WiFi settings
    if (doc.containsKey("ssid")) {
        String newSSID = doc["ssid"].as<String>();
        // Validated only when it changes: the UI sends the loaded value back on
        // every save, and an imported one must not block unrelated saves
        if (newSSID != cfg.ssid && newSSID.length() > WIFI_SSID_MAX_LEN) {
            sendJsonError(request, 400, "AP SSID: max 32 characters");
            return;
        }
        if (newSSID.length() > 0 && newSSID != cfg.ssid) {
            cfg.ssid = newSSID;
            configChanged = true;
            log_msg(LOG_INFO, "WiFi SSID: %s", newSSID.c_str());
        }
    }

    if (doc.containsKey("password")) {
        String newPassword = doc["password"].as<String>();
        // Empty keeps the current password; otherwise WPA2 needs 8-64. Validated
        // only when it changes (see the SSID above)
        if (newPassword.length() > 0 && newPassword != cfg.password &&
            (newPassword.length() < 8 || newPassword.length() > WIFI_PASSWORD_MAX_LEN)) {
            sendJsonError(request, 400, "AP password must be 8-64 characters or empty");
            return;
        }
        if (newPassword.length() >= 8 && newPassword != cfg.password) {
            cfg.password = newPassword;
            configChanged = true;
            log_msg(LOG_INFO, "WiFi password updated");
        }
    }

    if (doc.containsKey("wifi_ap_mode")) {
        int newVal = doc["wifi_ap_mode"];
        if (newVal >= WIFI_AP_DISABLED && newVal <= WIFI_AP_ALWAYS_ON && newVal != cfg.wifi_ap_mode) {
            cfg.wifi_ap_mode = (WifiApMode)newVal;
            configChanged = true;
            const char* modeNames[] = {"Disabled", "Temporary", "Always On"};
            log_msg(LOG_INFO, "WiFi AP mode: %s", modeNames[newVal]);
        }
    }

    if (doc.containsKey("wifi_mode")) {
        int mode = doc["wifi_mode"];
        if (mode >= BRIDGE_WIFI_MODE_AP && mode <= BRIDGE_WIFI_MODE_CLIENT && mode != cfg.wifi_mode) {
            cfg.wifi_mode = (BridgeWiFiMode)mode;
            configChanged = true;
            log_msg(LOG_INFO, "WiFi mode: %s", mode == BRIDGE_WIFI_MODE_AP ? "AP" : "Client");
        }
    }

    // WiFi networks array
    if (doc.containsKey("wifi_networks")) {
        JsonArray networks = doc["wifi_networks"];

        for (int i = 0; i < MAX_WIFI_NETWORKS && i < (int)networks.size(); i++) {
            JsonObject net = networks[i];

            if (net.containsKey("ssid")) {
                String newSSID = net["ssid"].as<String>();
                newSSID.trim();

                // Validate primary network in Client mode
                if (i == 0 && cfg.wifi_mode == BRIDGE_WIFI_MODE_CLIENT && newSSID.isEmpty()) {
                    sendJsonError(request, 400, "Primary network SSID cannot be empty");
                    return;
                }

                if (newSSID != cfg.wifi_networks[i].ssid) {
                    cfg.wifi_networks[i].ssid = newSSID;
                    wifiNetworksChanged = true;
                }
            }

            if (net.containsKey("password")) {
                String newPassword = net["password"].as<String>();
                if (newPassword.length() > 0 && newPassword.length() < 8) {
                    sendJsonError(request, 400, "WiFi password must be at least 8 characters or empty");
                    return;
                }
                if (newPassword != cfg.wifi_networks[i].password) {
                    cfg.wifi_networks[i].password = newPassword;
                    wifiNetworksChanged = true;
                }
            }

            if (net["hidden"].is<bool>()) {
                bool newHidden = net["hidden"];
                if (newHidden != cfg.wifi_networks[i].hidden) {
                    cfg.wifi_networks[i].hidden = newHidden;
                    wifiNetworksChanged = true;
                }
            }
        }

        if (wifiNetworksChanged) {
            configChanged = true;
            log_msg(LOG_INFO, "WiFi networks updated");
        }
    }

    // WiFi TX Power
    if (doc.containsKey("wifi_tx_power")) {
        uint8_t newTxPower = doc["wifi_tx_power"];
        if (newTxPower < 8 || newTxPower > 80) {
            sendJsonError(request, 400, "WiFi TX Power must be between 8 and 80");
            return;
        }
        if (newTxPower != cfg.wifi_tx_power) {
            cfg.wifi_tx_power = newTxPower;
            configChanged = true;
            log_msg(LOG_INFO, "WiFi TX Power: %d", newTxPower);
        }
    }

    // WiFi AP Channel
    if (doc.containsKey("wifi_ap_channel")) {
        uint8_t newChannel = doc["wifi_ap_channel"];
        if (newChannel < 1 || newChannel > 13) {
            sendJsonError(request, 400, "WiFi AP Channel must be between 1 and 13");
            return;
        }
        if (newChannel != cfg.wifi_ap_channel) {
            cfg.wifi_ap_channel = newChannel;
            configChanged = true;
            log_msg(LOG_INFO, "WiFi AP Channel: %d", newChannel);
        }
    }

    // mDNS Hostname
    if (doc.containsKey("mdns_hostname")) {
        String newHostname = doc["mdns_hostname"].as<String>();
        newHostname.trim();

        // Validate hostname (case-insensitive per RFC 1123)
        if (!hostname_is_valid(newHostname.c_str(), newHostname.length())) {
            sendJsonError(request, 400, "Invalid hostname: use a-z, A-Z, 0-9, - only, max 63 chars");
            return;
        }

        if (newHostname != cfg.mdns_hostname) {
            cfg.mdns_hostname = newHostname;
            configChanged = true;
            log_msg(LOG_INFO, "mDNS hostname: %s", newHostname.c_str());
        }
    }

    if (configChanged) {
        // A failed save (flash full / write error - config_save restores the
        // backup) must not be reported as success or trigger the reboot
        if (!config_save(&cfg)) {
            log_msg(LOG_ERROR, "Save failed: could not write configuration");
            sendJsonError(request, 500, "Failed to save configuration");
            return;
        }
        if (wifiNetworksChanged) {
            wifiResetAuthFlags();
        }
        cancelWiFiTimeout();

        sendJsonOk(request, "Configuration saved successfully! Device restarting...");
        scheduleReboot(3000);
    } else {
        request->send(200, "application/json",
            "{\"status\":\"unchanged\",\"message\":\"Configuration was not modified\"}");
    }
}

// Handle reset statistics
void handleResetStats(AsyncWebServerRequest *request) {
    log_msg(LOG_INFO, "Resetting statistics and logs...");
    // Use helper function with current time for g_deviceStats reset
    resetDeviceStatistics(g_deviceStats, millis());

    // Reset protocol statistics via bridge context accessor
    BridgeContext* ctx = getBridgeContext();
    if (ctx && ctx->protocol.stats) {
        ctx->protocol.stats->reset();
        log_msg(LOG_INFO, "Protocol statistics reset");
    }

    logging_clear();

    // Return JSON response for AJAX request
    sendJsonOk(request, "Statistics and logs cleared");
}

// Handle crash log JSON request
void handleCrashLogJson(AsyncWebServerRequest *request) {
    String json = crashlog_get_json();
    request->send(200, "application/json", json);
}

// Handle clear crash log request
void handleClearCrashLog(AsyncWebServerRequest *request) {
    crashlog_clear();
    sendJsonOk(request);
}

// Handle browser time sync (once per boot)
void handleTimeSync(AsyncWebServerRequest *request) {
    if (!request->hasParam("epoch")) {
        sendJsonError(request, 400, "Missing epoch parameter");
        return;
    }
    uint32_t epoch = request->getParam("epoch")->value().toInt();
    if (epoch < 1700000000) {  // ~Nov 2023 sanity check
        sendJsonError(request, 400, "Invalid epoch");
        return;
    }
    crashlog_sync_time(epoch);
    sendJsonOk(request);
}

// Handle test crash request - triggers intentional crash for coredump testing
void handleTestCrash(AsyncWebServerRequest *request) {
    log_msg(LOG_WARNING, "Test crash requested via web interface");
    request->send(200, "text/plain", "Triggering test crash in 2 seconds...\nDevice will reboot and crash log will be available after restart.");

    // The response goes out only after this handler returns: crash later
    // from the scheduler instead of blocking async_tcp here
    scheduleTestCrash(2000);
}

// Export configuration as downloadable JSON file
void handleExportConfig(AsyncWebServerRequest *request) {
    log_msg(LOG_INFO, "Configuration export requested");

    // Use mDNS hostname for filename (identifies device)
    char filename[80];
    snprintf(filename, sizeof(filename), "%s-config.json", config.mdns_hostname.c_str());

    // Stream JSON response to avoid large String allocation
    auto* res = request->beginResponseStream("application/json");

    // Build Content-Disposition header with filename
    char contentDisposition[128];
    snprintf(contentDisposition, sizeof(contentDisposition),
             "attachment; filename=\"%s\"", filename);
    res->addHeader("Content-Disposition", contentDisposition);
    res->addHeader("Connection", "close");

    // The Device 1 command list lives in its own file; the export carries it
    config_to_json_stream(*res, &config, [](JsonDocument& doc) {
        UartCommands::toJson(doc["uart_commands"].to<JsonArray>());
    });
    request->send(res);
}

// Factory reset - restore all settings to defaults
void handleFactoryReset(AsyncWebServerRequest *request) {
    log_msg(LOG_WARNING, "Factory reset requested via web interface");

    // Write defaults straight to flash without touching the live config
    // (other tasks read it; a failed save must leave it intact)
    Config defaultConfig;
    config_init(&defaultConfig);
    if (!config_save(&defaultConfig)) {
        log_msg(LOG_ERROR, "Factory reset failed: could not save configuration");
        sendJsonError(request, 500, "Failed to save configuration");
        return;
    }

    UartCommands::clear();
    log_msg(LOG_INFO, "Configuration reset to factory defaults");

    // The response goes out only after this handler returns: reboot from
    // the scheduler instead of restarting here
    sendJsonOk(request, "Factory reset complete");
    scheduleReboot(1000);
}

// Import configuration from uploaded JSON file
// Release the upload state and clear the request's pointer: the library
// free()s a non-null _tempObject in the request destructor
static void releaseImportData(AsyncWebServerRequest *request) {
    ImportData* importData = static_cast<ImportData*>(request->_tempObject);
    if (!importData) return;
    if (importData->ptr) heap_caps_free(importData->ptr);
    free(importData);
    request->_tempObject = nullptr;
}

void handleImportConfig(AsyncWebServerRequest *request) {
    ImportData* importData = static_cast<ImportData*>(request->_tempObject);

    // Upload problems recorded by the upload handler, answered once here
    const char* uploadError = nullptr;
    int uploadStatus = 400;
    if (!importData) {
        uploadError = "No file uploaded";
    } else if (importData->allocFailed) {
        uploadError = "Memory allocation failed";
        uploadStatus = 507;
    } else if (importData->tooLarge) {
        uploadError = "Config too large";
        uploadStatus = 413;
    } else if (!importData->complete || !importData->ptr) {
        uploadError = "Incomplete upload";
    }
    if (uploadError) {
        log_msg(LOG_ERROR, "Import failed: %s", uploadError);
        releaseImportData(request);
        sendJsonError(request, uploadStatus, uploadError);
        return;
    }

    log_msg(LOG_INFO, "Configuration import requested, content length: %zu", importData->len);

    // Log first 100 characters for debugging (safe for display)
    size_t previewLen = importData->len > 100 ? 100 : importData->len;
    char preview[101];
    strncpy(preview, importData->ptr, previewLen);
    preview[previewLen] = '\0';
    log_msg(LOG_DEBUG, "JSON preview: %s", preview);

    // Parse configuration from PSRAM buffer
    Config tempConfig;
    config_init(&tempConfig);

    // Create String from buffer for compatibility with existing config_load_from_json
    String jsonString(importData->ptr);

    // Release the upload buffer on BOTH paths
    releaseImportData(request);

    // Any JSON would load (missing settings = defaults): accept only a config
    // export, so a wrong file cannot reset the device
    const char* notConfig = config_import_check(jsonString);
    if (notConfig) {
        log_msg(LOG_ERROR, "Import refused: %s", notConfig);
        sendJsonResult(request, 400, notConfig);
        return;
    }

    bool parsed = config_load_from_json(&tempConfig, jsonString);

    if (!parsed) {
        log_msg(LOG_ERROR, "Import failed: JSON parsing error");
        sendJsonError(request, 400, "Invalid configuration file");
        return;
    }

    // Persist the imported configuration WITHOUT touching the live config:
    // other tasks read the global Config concurrently (bridge core, logging,
    // wifi), and a whole-struct assignment reassigns every String member,
    // freeing heap buffers under their feet. The file is written straight
    // from tempConfig; the device picks it up on the scheduled reboot.
    if (!config_save(&tempConfig)) {
        log_msg(LOG_ERROR, "Import failed: could not save configuration");
        sendJsonError(request, 500, "Failed to save configuration");
        return;
    }

    // Device 1 command list, if the file carries one (a file without the key
    // leaves the saved list as it is)
    JsonDocument cmdsFilter;
    cmdsFilter["uart_commands"] = true;
    JsonDocument cmdsDoc;
    if (!deserializeJson(cmdsDoc, jsonString, DeserializationOption::Filter(cmdsFilter))) {
        String err;
        if (!UartCommands::importVariant(cmdsDoc.as<JsonVariantConst>(), err)) {
            log_msg(LOG_WARNING, "Import: UART command list skipped: %s", err.c_str());
        }
    }

    log_msg(LOG_INFO, "Configuration imported successfully, restarting...");

    sendJsonOk(request, "Configuration imported successfully! Device restarting...");
    scheduleReboot(3000);
}

// Get client IP address
void handleClientIP(AsyncWebServerRequest *request) {
    String clientIP = request->client()->remoteIP().toString();
    log_msg(LOG_DEBUG, "Client IP requested: %s", clientIP.c_str());
    request->send(200, "text/plain", clientIP);
}

// Handle SBUS source switching
void handleSbusSetSource(AsyncWebServerRequest *request) {
    if (!request->hasParam("source")) {
        sendJsonError(request, 400, "Missing source parameter");
        return;
    }

    String sourceStr = request->getParam("source")->value();
    SbusRouter* router = SbusRouter::getInstance();

    // Exactly one digit, and a source the router actually has: an unconfigured
    // one would stop all SBUS output in manual mode
    if (sourceStr.length() != 1 || !isDigit(sourceStr[0]) ||
        !router->isSourceConfigured(sourceStr[0] - '0')) {
        sendJsonError(request, 400, "Invalid source");
        return;
    }
    uint8_t source = sourceStr[0] - '0';

    // Switch to manual mode and set source
    router->setMode(SbusRouter::MODE_MANUAL);
    router->setManualSource(source);

    JsonDocument doc;
    doc["status"] = "ok";
    doc["source"] = source;
    doc["mode"] = "manual";

    String response;
    serializeJson(doc, response);
    request->send(200, "application/json", response);

    log_msg(LOG_INFO, "SBUS manual source set to %d", source);
}

void handleSbusSetMode(AsyncWebServerRequest *request) {
    if (!request->hasParam("mode")) {
        sendJsonError(request, 400, "Missing mode parameter");
        return;
    }

    String modeStr = request->getParam("mode")->value();
    int mode = modeStr.toInt();

    if (mode != 0 && mode != 1) {
        sendJsonError(request, 400, "Invalid mode (0=AUTO, 1=MANUAL)");
        return;
    }

    SbusRouter* router = SbusRouter::getInstance();
    router->setMode(mode == 0 ? SbusRouter::MODE_AUTO : SbusRouter::MODE_MANUAL);

    JsonDocument doc;
    doc["status"] = "ok";
    doc["mode"] = mode;

    String response;
    serializeJson(doc, response);
    request->send(200, "application/json", response);

    log_msg(LOG_INFO, "SBUS mode changed to %s", mode == 0 ? "AUTO" : "MANUAL");
}


// Helper to add SBUS source info to JSON array
static void addSbusSourceToJson(JsonArray& sources, SbusRouter* router,
                                 uint8_t sourceId, const char* name) {
    JsonObject src = sources.add<JsonObject>();
    src["id"] = sourceId;
    src["name"] = name;
    src["configured"] = router->isSourceConfigured(sourceId);
    src["quality"] = router->getSourceQuality(sourceId);
    src["priority"] = router->getSourcePriority(sourceId);
    src["hasData"] = router->getSourceHasData(sourceId);
    src["valid"] = router->getSourceIsValid(sourceId);
    src["hasFailsafe"] = router->getSourceHasFailsafe(sourceId);
    src["framesReceived"] = router->getSourceFramesReceived(sourceId);
}

// Get current SBUS source status
void handleSbusStatus(AsyncWebServerRequest *request) {
    JsonDocument doc;
    doc["status"] = "ok";

    SbusRouter* router = SbusRouter::getInstance();

    // Router state
    doc["mode"] = router->getMode();  // 0=AUTO, 1=MANUAL
    doc["state"] = router->getState();  // 0=OK, 1=HOLD, 2=FAILSAFE
    doc["activeSource"] = router->getActiveSource();

    // Sources array
    JsonArray sources = doc["sources"].to<JsonArray>();

    // Names carry the RX pin the firmware is built with (differs per board / custom env)
    if (config.device1.role == D1_SBUS_IN) {
        static char device1Name[24];
        snprintf(device1Name, sizeof(device1Name), "Device1 (GPIO%d)", UART_RX_PIN);
        addSbusSourceToJson(sources, router, SBUS_SOURCE_DEVICE1, device1Name);
    }
    if (config.device2.role == D2_SBUS_IN) {
        static char device2Name[24];
        snprintf(device2Name, sizeof(device2Name), "Device2 (GPIO%d)", DEVICE2_UART_RX_PIN);
        addSbusSourceToJson(sources, router, SBUS_SOURCE_DEVICE2, device2Name);
    }
    if (config.device3.role == D3_SBUS_IN) {
        static char device3Name[24];
        snprintf(device3Name, sizeof(device3Name), "Device3 (GPIO%d)", DEVICE3_UART_RX_PIN);
        addSbusSourceToJson(sources, router, SBUS_SOURCE_DEVICE3, device3Name);
    }
    if (config.device4.role == D4_SBUS_UDP_RX)
        addSbusSourceToJson(sources, router, SBUS_SOURCE_UDP, "Device4 (UDP)");

    // Statistics
    doc["framesRouted"] = router->getFramesRouted();
    doc["repeatedFrames"] = router->getRepeatedFrames();

    String response;
    serializeJson(doc, response);
    request->send(200, "application/json", response);
}

// Get RC channel values for web UI monitor
void handleRcChannels(AsyncWebServerRequest *request) {
    JsonDocument doc;
    JsonArray ch = doc["ch"].to<JsonArray>();
    for (int i = 0; i < RC_CHANNEL_COUNT; i++) {
        ch.add(rcChannels.channels[i]);
    }
    doc["age"] = rcChannels.lastUpdateMs ? millis() - rcChannels.lastUpdateMs : -1;

    String response;
    serializeJson(doc, response);
    request->send(200, "application/json", response);
}
