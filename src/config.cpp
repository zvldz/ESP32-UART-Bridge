#include "config.h"
#include "logging.h"
#include "defines.h"
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <Preferences.h>

// Configuration constants
#define DEFAULT_BAUDRATE        115200
#define DEFAULT_UDP_PORT        14560
#define JSON_PREVIEW_SIZE       200
// IP_BUFFER_SIZE is defined in device_types.h next to Device4Config::target_ip

// Range-clamp helpers live in config_clamps.h (header-only) so the native
// unit tests exercise exactly the code the firmware runs
#include "config_clamps.h"
#include "protocols/rc_text_format.h"

// Enum-typed fields keep the full int value in the struct, so they can be
// clamped after loading. Narrow integer fields (uint8_t/uint16_t) are validated
// at the JSON read site instead (see clamp_u8 / clamp_int calls in
// config_load_from_json). Shared by boot load and config import.
static void config_clamp_ranges(Config* config) {
    config->log_level_web = (LogLevel)clamp_int("log.web", config->log_level_web, LOG_OFF, LOG_DEBUG, LOG_WARNING);
    config->log_level_uart = (LogLevel)clamp_int("log.uart", config->log_level_uart, LOG_OFF, LOG_DEBUG, LOG_WARNING);
    config->log_level_network = (LogLevel)clamp_int("log.network", config->log_level_network, LOG_OFF, LOG_DEBUG, LOG_OFF);

    config->wifi_mode = (BridgeWiFiMode)clamp_int("wifi.mode", config->wifi_mode,
        BRIDGE_WIFI_MODE_AP, BRIDGE_WIFI_MODE_AP_STA, BRIDGE_WIFI_MODE_AP);
    config->wifi_ap_mode = (WifiApMode)clamp_int("wifi.ap_mode", config->wifi_ap_mode,
        WIFI_AP_DISABLED, WIFI_AP_ALWAYS_ON, WIFI_AP_TEMPORARY);
}

// Helper function to create JsonDocument for config operations
// Uses the default allocator (internal heap): config JSON is small enough,
// PSRAM brings no benefit here
static JsonDocument createConfigJsonDocument() {
    return JsonDocument();
}

// Helper functions for string conversion
const char* parity_to_string(uart_parity_t parity) {
    switch(parity) {
        case UART_PARITY_DISABLE: return "none";
        case UART_PARITY_EVEN: return "even";
        case UART_PARITY_ODD: return "odd";
        default: return "none";
    }
}

uart_parity_t string_to_parity(const char* str) {
    if (strcmp(str, "even") == 0) return UART_PARITY_EVEN;
    if (strcmp(str, "odd") == 0) return UART_PARITY_ODD;
    return UART_PARITY_DISABLE;
}

const char* word_length_to_string(uart_word_length_t length) {
    switch(length) {
        case UART_DATA_7_BITS: return "7";
        case UART_DATA_8_BITS: return "8";
        default: return "8";
    }
}

uart_word_length_t string_to_word_length(uint8_t bits) {
    switch(bits) {
        case 7: return UART_DATA_7_BITS;
        case 8:
        default: return UART_DATA_8_BITS;
    }
}

const char* stop_bits_to_string(uart_stop_bits_t bits) {
    switch(bits) {
        case UART_STOP_BITS_1: return "1";
        case UART_STOP_BITS_1_5: return "1.5";
        case UART_STOP_BITS_2: return "2";
        default: return "1";
    }
}

uart_stop_bits_t string_to_stop_bits(uint8_t bits) {
    switch(bits) {
        case 2: return UART_STOP_BITS_2;
        case 1:
        default: return UART_STOP_BITS_1;
    }
}

// Helper function to set device role defaults
static void setDeviceDefaults(Config* config) {
    config->device1.role = D1_UART1;
    config->device1.sbusOutputFormat = SBUS_FMT_BINARY;
    config->device1.crsfFilter = CRSF_FILTER_ALL;
    config->device2.role = D2_USB;
    config->device2.sbusOutputFormat = SBUS_FMT_BINARY;
    config->device2.outRate = 50;
    config->device2.crsfFilter = CRSF_FILTER_ALL;
    config->device3.role = D3_NONE;
    config->device3.sbusOutputFormat = SBUS_FMT_BINARY;
    config->device3.outRate = 50;
    config->device3.crsfFilter = CRSF_FILTER_ALL;
    config->device4.role = D4_NONE;
}

// Initialize configuration with defaults
void config_init(Config* config) {
    // Set configuration version
    config->config_version = CURRENT_CONFIG_VERSION;

    // Set default values with ESP-IDF types
    config->baudrate = DEFAULT_BAUDRATE;
    config->databits = UART_DATA_8_BITS;
    config->parity = UART_PARITY_DISABLE;
    config->stopbits = UART_STOP_BITS_1;
    config->flowcontrol = false;
    config->uart1InvertRx = false;
    config->uart1InvertTx = false;
    config->ledSwapRG = false;
    config->gnssJammingLed = false;
    config->uartCmdsCard = false;
    config->ssid = "";  // Empty = auto-generate unique SSID on first AP start
    config->password = DEFAULT_AP_PASSWORD;
    config->wifi_ap_mode = WIFI_AP_TEMPORARY;  // Default: WiFi on at boot, auto-disable after 5 min

    // WiFi Client mode defaults
    config->wifi_mode = BRIDGE_WIFI_MODE_AP;  // Default to AP mode
    for (int i = 0; i < MAX_WIFI_NETWORKS; i++) {
        config->wifi_networks[i].ssid = "";
        config->wifi_networks[i].password = "";
        config->wifi_networks[i].hidden = false;
    }
    config->wifi_tx_power = DEFAULT_WIFI_TX_POWER;
    config->wifi_ap_channel = 1;  // Default AP channel
    config->mdns_hostname = "";  // Empty = auto-generate on startup
    config->device_version = DEVICE_VERSION;
    config->device_name = DEVICE_NAME;
    config->usb_mode = USB_MODE_DEVICE;  // Default to Device mode for compatibility

    // Device roles defaults
    setDeviceDefaults(config);

    // Device 4 defaults
    strcpy(config->device4_config.target_ip, "");
    config->device4_config.port = DEFAULT_UDP_PORT;
    config->device4_config.auto_broadcast = false;
    config->device4_config.sbusOutputFormat = SBUS_FMT_BINARY;
    config->device4_config.udpSourceTimeout = 1000;  // Default 1 second
    config->device4_config.udpSendRate = 50;  // Default 50 Hz
    config->device4_config.crsfFilter = CRSF_FILTER_ALL;

    // Log levels defaults
    config->log_level_web = LOG_WARNING;
    config->log_level_uart = LOG_WARNING;
    config->log_level_network = LOG_OFF;

    // Protocol optimization default
    config->protocolOptimization = PROTOCOL_NONE;

    // UDP batching default
    config->udpBatchingEnabled = true;

    // MAVLink routing default
    config->mavlinkRouting = false;
    config->nmeaUsbInputFilter = true;
    config->nmeaTcpInputFilter = true;

    // SBUS settings defaults
    config->sbusTimingKeeper = false;  // Disabled by default
    config->rcTextFormat = RC_TEXT_ESP_BRIDGE;

#if defined(MINIKIT_BT_ENABLED) || defined(BLE_ENABLED)
    // Device 5 (Bluetooth) defaults
    // Note: BT name uses mdns_hostname, "Just Works" pairing
    config->device5_config.role = D5_NONE;
    config->device5_config.btSendRate = 50;  // 50 Hz default for SBUS Text
    config->device5_config.crsfFilter = CRSF_FILTER_ALL;
#endif
}

// Reset WiFi settings to defaults (AP mode, empty credentials)
// On next boot, unique SSID and hostname will be auto-generated
void config_reset_wifi(Config* config) {
    config->wifi_mode = BRIDGE_WIFI_MODE_AP;
    config->ssid = "";  // Empty = auto-generate unique SSID on startup
    config->password = DEFAULT_AP_PASSWORD;
    for (int i = 0; i < MAX_WIFI_NETWORKS; i++) {
        config->wifi_networks[i].ssid = "";
        config->wifi_networks[i].password = "";
        config->wifi_networks[i].hidden = false;
    }
    config->mdns_hostname = "";  // Empty = auto-generate on startup
    config->wifi_tx_power = DEFAULT_WIFI_TX_POWER;
}

// Migrate configuration from old versions
// Note: Versions 1-8 were alpha/internal, first public release was v2.18.7 with config v9
void config_migrate(Config* config) {
    // Pre-release configs (v1-8): reset to defaults
    if (config->config_version < 9) {
        log_msg(LOG_WARNING, "Pre-release config v%d detected, resetting to defaults", config->config_version);
        config_init(config);
        return;
    }

    // v9 → v10: Multi-WiFi networks
    // Migration handled in config_load_from_json() via fallback:
    // old client_ssid/client_password → wifi_networks[0]
    if (config->config_version == 9) {
        log_msg(LOG_INFO, "Migrating config v9 → v10 (multi-WiFi networks)");
        config->config_version = CURRENT_CONFIG_VERSION;
    }
}

// Restore config.json from backup.json (last known-good copy made by config_save)
// Returns true if the backup was moved into place
static bool config_restore_backup() {
    if (!LittleFS.exists("/backup.json")) {
        return false;
    }
    if (LittleFS.exists("/config.json")) {
        LittleFS.remove("/config.json");
    }
    if (!LittleFS.rename("/backup.json", "/config.json")) {
        return false;
    }
    log_msg(LOG_WARNING, "Config restored from backup.json");
    return true;
}

// Load configuration from LittleFS
void config_load(Config* config) {
    // Missing config.json (e.g. power loss between backup-rename and write):
    // bring the backup into place before falling back to defaults
    if (!LittleFS.exists("/config.json") && !config_restore_backup()) {
        config_save(config);  // Create default config file
        return;
    }

    File file = LittleFS.open("/config.json", "r");
    if (!file) {
        return;
    }

    String jsonString = file.readString();
    file.close();

    uint16_t fileVersion = CURRENT_CONFIG_VERSION;
    bool loaded = config_load_from_json(config, jsonString, &fileVersion);

    // Corrupt or empty config.json: retry once from the backup copy
    if (!loaded && config_restore_backup()) {
        file = LittleFS.open("/config.json", "r");
        if (file) {
            jsonString = file.readString();
            file.close();
            loaded = config_load_from_json(config, jsonString, &fileVersion);
        }
    }
    if (!loaded) {
        return;  // keep defaults in RAM; files left as-is
    }

    if (fileVersion < CURRENT_CONFIG_VERSION) {
        // Persist the migrated config so migration runs once, not on every boot
        log_msg(LOG_INFO, "Config migrated from v%d to v%d, saving...", fileVersion, config->config_version);
        config_save(config);
    } else if (fileVersion > CURRENT_CONFIG_VERSION) {
        // Firmware downgrade: leave the newer file untouched on flash so a
        // future firmware upgrade still sees its full config (rewriting it
        // here would silently drop every key this firmware doesn't know)
        log_msg(LOG_WARNING, "Config file v%d is newer than firmware config v%d, not rewriting it",
                fileVersion, CURRENT_CONFIG_VERSION);
    }
}

// Load configuration from JSON string
const char* config_import_check(const String& jsonString) {
    JsonDocument doc;
    if (deserializeJson(doc, jsonString)) return "Not a valid JSON file";
    // Every export since config v9 has the version and these sections
    bool hasSection = doc["uart"].is<JsonObject>() || doc["wifi"].is<JsonObject>() ||
                      doc["devices"].is<JsonObject>();
    if (doc["config_version"].is<int>() && hasSection) return nullptr;
    if (doc.is<JsonArray>() || doc["uart_commands"].is<JsonArray>()) {
        return "This is a command list, not a configuration: use Import Commands";
    }
    return "Not a configuration file";
}

bool config_load_from_json(Config* config, const String& jsonString, uint16_t* fileVersion) {
    log_msg(LOG_DEBUG, "Parsing JSON config, length: %zu", jsonString.length());

    JsonDocument doc = createConfigJsonDocument();
    DeserializationError error = deserializeJson(doc, jsonString);

    if (error) {
        log_msg(LOG_ERROR, "Failed to parse configuration JSON: %s", error.c_str());
        String jsonPreview = jsonString.substring(0, JSON_PREVIEW_SIZE);
        log_msg(LOG_ERROR, "JSON content: %s", jsonPreview.c_str());  // First 200 chars
        return false;
    }

    log_msg(LOG_DEBUG, "JSON parsed successfully");

    // Missing config_version means version 1 (before versioning was added)
    if (!doc["config_version"].is<int>()) {
        config->config_version = 1;
    } else {
        config->config_version = doc["config_version"] | CURRENT_CONFIG_VERSION;
    }

    // Report the pre-migration file version to the caller
    if (fileVersion) {
        *fileVersion = config->config_version;
    }

    // Load UART settings
    if (doc["uart"].is<JsonObject>()) {
        config->baudrate = clamp_int("uart.baudrate", doc["uart"]["baudrate"] | DEFAULT_BAUDRATE,
            UART_BAUDRATE_MIN, UART_BAUDRATE_MAX, DEFAULT_BAUDRATE);

        // Load string values (current format)
        String databits = doc["uart"]["databits"] | "8";
        config->databits = string_to_word_length(databits.toInt());

        String parity = doc["uart"]["parity"] | "none";
        config->parity = string_to_parity(parity.c_str());

        String stopbits = doc["uart"]["stopbits"] | "1";
        config->stopbits = string_to_stop_bits(stopbits.toInt());

        config->flowcontrol = doc["uart"]["flowcontrol"] | false;
        config->uart1InvertRx = doc["uart"]["invert_rx"] | false;
        config->uart1InvertTx = doc["uart"]["invert_tx"] | false;
    }

    // System settings
    config->ledSwapRG = doc["system"]["led_swap_rg"] | false;
    config->gnssJammingLed = doc["system"]["gnss_jamming_led"] | false;
    config->uartCmdsCard = doc["system"]["uart_cmds_card"] | false;

    // Load WiFi settings
    if (doc["wifi"].is<JsonObject>()) {
        config->ssid = doc["wifi"]["ssid"] | "";  // Empty = auto-generate unique SSID
        config->password = doc["wifi"]["password"] | DEFAULT_AP_PASSWORD;

        // Load wifi_ap_mode with migration from old "permanent" field
        if (doc["wifi"].containsKey("ap_mode")) {
            config->wifi_ap_mode = (WifiApMode)(doc["wifi"]["ap_mode"] | WIFI_AP_DISABLED);
        } else if (doc["wifi"].containsKey("permanent")) {
            // Migration: permanent=true → ALWAYS_ON, permanent=false → DISABLED
            config->wifi_ap_mode = doc["wifi"]["permanent"].as<bool>() ? WIFI_AP_ALWAYS_ON : WIFI_AP_DISABLED;
        } else {
            config->wifi_ap_mode = WIFI_AP_TEMPORARY;
        }

        // Load WiFi mode
        config->wifi_mode = (BridgeWiFiMode)(doc["wifi"]["mode"] | BRIDGE_WIFI_MODE_AP);

        // Load WiFi networks array (new format) or migrate from old format
        if (doc["wifi"]["networks"].is<JsonArray>()) {
            // New format: array of networks
            JsonArray networks = doc["wifi"]["networks"];
            int i = 0;
            for (JsonObject net : networks) {
                if (i >= MAX_WIFI_NETWORKS) break;
                config->wifi_networks[i].ssid = net["ssid"] | "";
                config->wifi_networks[i].password = net["password"] | "";
                config->wifi_networks[i].hidden = net["hidden"] | false;  // Absent in older configs
                i++;
            }
            // Clear remaining slots
            for (; i < MAX_WIFI_NETWORKS; i++) {
                config->wifi_networks[i].ssid = "";
                config->wifi_networks[i].password = "";
                config->wifi_networks[i].hidden = false;
            }
        } else {
            // Migration from old format: client_ssid/client_password → networks[0]
            config->wifi_networks[0].ssid = doc["wifi"]["client_ssid"] | "";
            config->wifi_networks[0].password = doc["wifi"]["client_password"] | "";
            config->wifi_networks[0].hidden = false;
            for (int i = 1; i < MAX_WIFI_NETWORKS; i++) {
                config->wifi_networks[i].ssid = "";
                config->wifi_networks[i].password = "";
                config->wifi_networks[i].hidden = false;
            }
        }

        config->wifi_tx_power = clamp_u8("wifi.tx_power", doc["wifi"]["tx_power"] | (int)DEFAULT_WIFI_TX_POWER,
            8, 80, DEFAULT_WIFI_TX_POWER);
        // 0 = auto (resolved to channel 1 at AP start)
        config->wifi_ap_channel = clamp_u8("wifi.ap_channel", doc["wifi"]["ap_channel"] | 1, 0, 13, 1);
        config->mdns_hostname = doc["wifi"]["mdns_hostname"] | "";
        // Same rule as /save: an imported or hand-edited name feeds the mDNS
        // name, AP SSID, BT name and the export file header
        if (!hostname_is_valid(config->mdns_hostname.c_str(), config->mdns_hostname.length())) {
            log_msg(LOG_WARNING, "Config: invalid mdns_hostname '%s', using auto-generated name",
                    config->mdns_hostname.c_str());
            config->mdns_hostname = "";
        }

        // Safety check: AP SSID should not match any client network
        // (could happen due to config corruption or old migration bugs)
        for (int i = 0; i < MAX_WIFI_NETWORKS; i++) {
            if (!config->wifi_networks[i].ssid.isEmpty() &&
                config->ssid == config->wifi_networks[i].ssid) {
                log_msg(LOG_WARNING, "AP SSID matches client network #%d, clearing AP SSID", i + 1);
                config->ssid = "";  // Will be auto-generated on next AP start
                break;
            }
        }
    }

    // Load USB settings
    if (doc["usb"].is<JsonObject>()) {
        String mode = doc["usb"]["mode"] | "device";
#if defined(BOARD_MINIKIT_ESP32) || defined(BOARD_ESP32_S3_SUPER_MINI)
        // No USB Host on this board (MiniKit: no native USB; Super Mini: Device only)
        config->usb_mode = USB_MODE_DEVICE;
        if (mode == "host") {
            log_msg(LOG_WARNING, "USB Host mode not supported on this board, using Device mode");
        }
#else
        if (mode == "host") {
            config->usb_mode = USB_MODE_HOST;
        } else {
            config->usb_mode = USB_MODE_DEVICE;  // Default to device mode
        }
#endif
    }

    // Load device roles (new in v2)
    if (doc["devices"].is<JsonObject>()) {
        config->device1.role = clamp_u8("device1.role", doc["devices"]["device1"] | (int)D1_UART1,
            D1_UART1, D1_CRSF_IN, D1_UART1);
        config->device2.role = clamp_u8("device2.role", doc["devices"]["device2"] | (int)D2_USB,
            D2_NONE, D2_USB_CRSF_BRIDGE, D2_USB);
        // Load new format, migrate from old bool format if exists
        if (doc["devices"]["device2_sbus_format"].is<int>()) {
            config->device2.sbusOutputFormat = clamp_u8("device2.sbus_format",
                doc["devices"]["device2_sbus_format"] | (int)SBUS_FMT_BINARY, 0, 2, SBUS_FMT_BINARY);
        } else {
            // Migration: old bool format -> new enum (true -> TEXT, false -> BINARY)
            config->device2.sbusOutputFormat = doc["devices"]["device2_sbus_text"] | false ? SBUS_FMT_TEXT : SBUS_FMT_BINARY;
        }
        // Read new key first, fall back to old key for backwards compatibility
        config->device2.outRate = clamp_u8("device2.out_rate",
            doc["devices"]["device2_out_rate"] | doc["devices"]["device2_sbus_rate"] | 50, 10, 70, 50);
        config->device2.crsfFilter = clamp_crsf_filter("device2.crsf_filter",
            doc["devices"]["device2_crsf_filter"] | (int)CRSF_FILTER_ALL);
        config->device3.role = clamp_u8("device3.role", doc["devices"]["device3"] | (int)D3_NONE,
            D3_NONE, D3_CRSF_BRIDGE, D3_NONE);
        if (doc["devices"]["device3_sbus_format"].is<int>()) {
            config->device3.sbusOutputFormat = clamp_u8("device3.sbus_format",
                doc["devices"]["device3_sbus_format"] | (int)SBUS_FMT_BINARY, 0, 2, SBUS_FMT_BINARY);
        } else {
            config->device3.sbusOutputFormat = doc["devices"]["device3_sbus_text"] | false ? SBUS_FMT_TEXT : SBUS_FMT_BINARY;
        }
        config->device3.outRate = clamp_u8("device3.out_rate", doc["devices"]["device3_out_rate"] | 50, 10, 70, 50);
        config->device3.crsfFilter = clamp_crsf_filter("device3.crsf_filter",
            doc["devices"]["device3_crsf_filter"] | (int)CRSF_FILTER_ALL);
        config->device4.role = clamp_u8("device4.role", doc["devices"]["device4"] | (int)D4_NONE,
            D4_NONE, D4_NMEA_TCP, D4_NONE);
    }

    // Load Device 4 configuration (new in v5)
    if (doc["device4"].is<JsonObject>()) {
        const char* ip = doc["device4"]["target_ip"] | "";
        strncpy(config->device4_config.target_ip, ip, IP_BUFFER_SIZE);
        config->device4_config.target_ip[IP_BUFFER_SIZE] = '\0';
        config->device4_config.port = (uint16_t)clamp_int("device4.port",
            doc["device4"]["port"] | (int)DEFAULT_UDP_PORT, 1, 65535, DEFAULT_UDP_PORT);
        // device4.role JSON key is ignored on load: the authoritative role comes
        // from devices.device4 (the key is still written on save for compatibility)
        config->device4_config.auto_broadcast = doc["device4"]["auto_broadcast"] | false;
        // Load new format, migrate from old bool format if exists
        if (doc["device4"]["sbus_format"].is<int>()) {
            config->device4_config.sbusOutputFormat = clamp_u8("device4.sbus_format",
                doc["device4"]["sbus_format"] | (int)SBUS_FMT_BINARY, 0, 2, SBUS_FMT_BINARY);
        } else {
            config->device4_config.sbusOutputFormat = doc["device4"]["sbus_text"] | false ? SBUS_FMT_TEXT : SBUS_FMT_BINARY;
        }
        config->device4_config.udpSourceTimeout = (uint16_t)clamp_int("device4.udp_timeout",
            doc["device4"]["udp_timeout"] | 1000, 100, 5000, 1000);
        config->device4_config.udpSendRate = clamp_u8("device4.send_rate", doc["device4"]["send_rate"] | 50, 10, 70, 50);
        config->device4_config.crsfFilter = clamp_crsf_filter("device4.crsf_filter",
            doc["device4"]["crsf_filter"] | (int)CRSF_FILTER_ALL);
    }

#if defined(MINIKIT_BT_ENABLED) || defined(BLE_ENABLED)
    // Load Device 5 (Bluetooth) configuration
    // Note: BT name uses mdns_hostname, "Just Works" pairing
    if (doc["device5"].is<JsonObject>()) {
        config->device5_config.role = clamp_u8("device5.role", doc["device5"]["role"] | (int)D5_NONE,
            D5_NONE, D5_BT_CRSF_TEXT, D5_NONE);
        config->device5_config.btSendRate = clamp_u8("device5.bt_rate", doc["device5"]["btSendRate"] | 50, 10, 70, 50);
        config->device5_config.crsfFilter = clamp_crsf_filter("device5.crsf_filter",
            doc["device5"]["crsf_filter"] | (int)CRSF_FILTER_ALL);
    }
#endif

    // Load log levels (new in v2)
    if (doc["logging"].is<JsonObject>()) {
        config->log_level_web = (LogLevel)(doc["logging"]["web"] | LOG_WARNING);
        config->log_level_uart = (LogLevel)(doc["logging"]["uart"] | LOG_WARNING);
        config->log_level_network = (LogLevel)(doc["logging"]["network"] | LOG_OFF);
    }

    // Load protocol optimization (new in v7)
    if (doc["protocol"].is<JsonObject>()) {
        config->protocolOptimization = clamp_u8("protocol.optimization",
            doc["protocol"]["optimization"] | (int)PROTOCOL_NONE, PROTOCOL_RAW, PROTOCOL_NMEA, PROTOCOL_NONE);
        config->udpBatchingEnabled = doc["protocol"]["udp_batching"] | true;
        config->mavlinkRouting = doc["protocol"]["mavlink_routing"] | false;
        config->nmeaUsbInputFilter = doc["protocol"]["nmea_usb_filter"] | true;
        config->nmeaTcpInputFilter = doc["protocol"]["nmea_tcp_filter"] | true;
        config->sbusTimingKeeper = doc["protocol"]["sbus_timing_keeper"] | false;
        config->rcTextFormat = clamp_u8("protocol.rc_text_format",
            doc["protocol"]["rc_text_format"] | (int)RC_TEXT_ESP_BRIDGE, RC_TEXT_ESP_BRIDGE, RC_TEXT_FORMAT_MAX,
            RC_TEXT_ESP_BRIDGE);
    }

    // System settings like device_version and device_name are NOT loaded from file
    // They always use compiled-in values from defines.h
    config->device_version = DEVICE_VERSION;
    config->device_name = DEVICE_NAME;

    // Clamp loaded values to the same ranges the web form enforces
    config_clamp_ranges(config);

    // Migrate if needed
    config_migrate(config);

    // Board-specific role validation
#ifdef DEVICE2_UART_NOT_AVAILABLE
    // Device 2 UART pins do not exist here (MiniKit: GPIO8/9 are SPI flash
    // lines) - e.g. a config imported from an S3 board. The UART bridge maps
    // to the USB bridge (same data, other port); SBUS roles have no
    // equivalent and are disabled
    if (config->device2.role == D2_UART2) {
        log_msg(LOG_WARNING, "D2_UART2 not available on this board, switching to D2_USB");
        config->device2.role = D2_USB;
    } else if (config->device2.role == D2_SBUS_IN || config->device2.role == D2_SBUS_OUT) {
        log_msg(LOG_WARNING, "Device 2 SBUS role not available on this board (no UART2 pins), disabling Device 2");
        config->device2.role = D2_NONE;
    }
#endif

    return true;
}

// Helper function to populate JsonDocument with config data
static void populateConfigExportJson(JsonDocument& doc, const Config* config) {
    // Configuration version
    doc["config_version"] = CURRENT_CONFIG_VERSION;

    // UART settings
    doc["uart"]["baudrate"] = config->baudrate;
    doc["uart"]["databits"] = word_length_to_string(config->databits);
    doc["uart"]["parity"] = parity_to_string(config->parity);
    doc["uart"]["stopbits"] = stop_bits_to_string(config->stopbits);
    doc["uart"]["flowcontrol"] = config->flowcontrol;
    doc["uart"]["invert_rx"] = config->uart1InvertRx;
    doc["uart"]["invert_tx"] = config->uart1InvertTx;

    // System settings
    doc["system"]["led_swap_rg"] = config->ledSwapRG;
    doc["system"]["gnss_jamming_led"] = config->gnssJammingLed;
    doc["system"]["uart_cmds_card"] = config->uartCmdsCard;

    // WiFi settings
    doc["wifi"]["ssid"] = config->ssid;
    doc["wifi"]["password"] = config->password;
    doc["wifi"]["ap_mode"] = (int)config->wifi_ap_mode;

    // WiFi mode and client networks
    doc["wifi"]["mode"] = config->wifi_mode;
    JsonArray networks = doc["wifi"]["networks"].to<JsonArray>();
    for (int i = 0; i < MAX_WIFI_NETWORKS; i++) {
        if (!config->wifi_networks[i].ssid.isEmpty()) {
            JsonObject net = networks.add<JsonObject>();
            net["ssid"] = config->wifi_networks[i].ssid;
            net["password"] = config->wifi_networks[i].password;
            if (config->wifi_networks[i].hidden) {
                net["hidden"] = true;  // Written only when set (keeps the file small)
            }
        }
    }
    doc["wifi"]["tx_power"] = config->wifi_tx_power;
    doc["wifi"]["ap_channel"] = config->wifi_ap_channel;
    doc["wifi"]["mdns_hostname"] = config->mdns_hostname;

    // USB settings
    switch(config->usb_mode) {
        case USB_MODE_HOST:
            doc["usb"]["mode"] = "host";
            break;
        case USB_MODE_DEVICE:
        default:
            doc["usb"]["mode"] = "device";
            break;
    }

    // Device roles
    doc["devices"]["device1"] = config->device1.role;
    doc["devices"]["device2"] = config->device2.role;
    doc["devices"]["device2_sbus_format"] = config->device2.sbusOutputFormat;
    doc["devices"]["device2_out_rate"] = config->device2.outRate;
    doc["devices"]["device2_crsf_filter"] = config->device2.crsfFilter;
    doc["devices"]["device3"] = config->device3.role;
    doc["devices"]["device3_sbus_format"] = config->device3.sbusOutputFormat;
    doc["devices"]["device3_out_rate"] = config->device3.outRate;
    doc["devices"]["device3_crsf_filter"] = config->device3.crsfFilter;
    doc["devices"]["device4"] = config->device4.role;

    // Save Device 4 configuration
    doc["device4"]["target_ip"] = config->device4_config.target_ip;
    doc["device4"]["port"] = config->device4_config.port;
    doc["device4"]["role"] = config->device4.role;
    doc["device4"]["auto_broadcast"] = config->device4_config.auto_broadcast;
    doc["device4"]["sbus_format"] = config->device4_config.sbusOutputFormat;
    doc["device4"]["udp_timeout"] = config->device4_config.udpSourceTimeout;
    doc["device4"]["send_rate"] = config->device4_config.udpSendRate;
    doc["device4"]["crsf_filter"] = config->device4_config.crsfFilter;

    // Log levels
    doc["logging"]["web"] = config->log_level_web;
    doc["logging"]["uart"] = config->log_level_uart;
    doc["logging"]["network"] = config->log_level_network;

    // Protocol optimization
    doc["protocol"]["optimization"] = config->protocolOptimization;
    doc["protocol"]["udp_batching"] = config->udpBatchingEnabled;
    doc["protocol"]["mavlink_routing"] = config->mavlinkRouting;
    doc["protocol"]["nmea_usb_filter"] = config->nmeaUsbInputFilter;
    doc["protocol"]["nmea_tcp_filter"] = config->nmeaTcpInputFilter;
    doc["protocol"]["sbus_timing_keeper"] = config->sbusTimingKeeper;
    doc["protocol"]["rc_text_format"] = config->rcTextFormat;

#if defined(MINIKIT_BT_ENABLED) || defined(BLE_ENABLED)
    // Device 5 (Bluetooth) configuration
    // Note: BT name uses mdns_hostname, "Just Works" pairing
    doc["device5"]["role"] = config->device5_config.role;
    doc["device5"]["btSendRate"] = config->device5_config.btSendRate;
    doc["device5"]["crsf_filter"] = config->device5_config.crsfFilter;
#endif

    // Note: device_version and device_name are NOT saved - always use compiled values
}

// Convert configuration to JSON string
String config_to_json(Config* config) {
    JsonDocument doc = createConfigJsonDocument();
    populateConfigExportJson(doc, config);

    String result;
    serializeJson(doc, result);
    return result;
}

// Stream configuration JSON directly to Print output
void config_to_json_stream(Print& output, const Config* config,
                           void (*addExtra)(JsonDocument& doc)) {
    JsonDocument doc = createConfigJsonDocument();
    populateConfigExportJson(doc, config);
    if (addExtra) addExtra(doc);
    serializeJson(doc, output);
}

// Save configuration to LittleFS
bool config_save(Config* config) {
    log_msg(LOG_INFO, "Saving configuration to LittleFS...");

    // Create backup of current config
    if (LittleFS.exists("/config.json")) {
        if (LittleFS.exists("/backup.json")) {
            LittleFS.remove("/backup.json");
        }
        LittleFS.rename("/config.json", "/backup.json");
    }

    // Get configuration JSON
    String jsonString = config_to_json(config);

    File file = LittleFS.open("/config.json", "w");
    if (!file) {
        log_msg(LOG_ERROR, "Failed to create config file");
        // Roll back: keep the last known-good config on flash
        config_restore_backup();
        return false;
    }

    // A short write (e.g. flash full) returns a non-zero count, so compare
    // against the full length
    size_t written = file.print(jsonString);
    file.close();

    if (written != jsonString.length()) {
        log_msg(LOG_ERROR, "Failed to write config file (%u of %u bytes)",
                (unsigned)written, (unsigned)jsonString.length());
        // Roll back: drop the partial file, put the last known-good config back
        if (!config_restore_backup()) {
            LittleFS.remove("/config.json");
        }
        return false;
    }

    log_msg(LOG_INFO, "Configuration saved successfully");

#if defined(MINIKIT_BT_ENABLED) || defined(BLE_ENABLED)
    // Duplicate D5 config to Preferences for btInUse()/bleInUse() early access
    // Called by Arduino before LittleFS is mounted. Written only after a
    // successful save so it never disagrees with config.json on flash.
    Preferences prefs;
    prefs.begin("btconfig", false);
    prefs.putUChar("d5_role", config->device5_config.role);
    prefs.putUChar("d5_rate", config->device5_config.btSendRate);
    prefs.end();
#endif
    return true;
}