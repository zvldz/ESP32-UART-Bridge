#ifndef CONFIG_H
#define CONFIG_H

#include "types.h"
#include <ArduinoJson.h>

// Current configuration version
#define CURRENT_CONFIG_VERSION 10  // Increased from 9 to 10 for multi-WiFi networks

// Default values
#define DEFAULT_WIFI_TX_POWER   52      // 13dBm (52 * 0.25dBm) - Medium power
// MAX_WIFI_NETWORKS is defined in device_types.h next to the wifi_networks[] array

// Configuration management interface
void config_init(Config* config);
void config_load(Config* config);
bool config_save(Config* config);  // true only if the full file was written
void config_migrate(Config* config);
void config_reset_wifi(Config* config);  // Reset WiFi settings to defaults (AP mode)
// fileVersion (optional): receives the config version read from the JSON
// before migration — lets the caller detect migration/downgrade reliably
bool config_load_from_json(Config* config, const String& jsonString, uint16_t* fileVersion = nullptr);
// Import check: is this JSON a configuration export? config_load_from_json()
// accepts any JSON (missing settings take their defaults), so another JSON
// file would import as a factory reset. Returns nullptr if it is a config,
// else the reason to show
const char* config_import_check(const String& jsonString);
String config_to_json(Config* config);
// addExtra (optional) adds fields kept outside Config to the document before
// it is written (e.g. the Device 1 command list in the export)
void config_to_json_stream(Print& output, const Config* config,
                           void (*addExtra)(JsonDocument& doc) = nullptr);

// Helper functions for string conversion
const char* parity_to_string(uart_parity_t parity);
uart_parity_t string_to_parity(const char* str);
const char* word_length_to_string(uart_word_length_t length);
uart_word_length_t string_to_word_length(uint8_t bits);
const char* stop_bits_to_string(uart_stop_bits_t bits);
uart_stop_bits_t string_to_stop_bits(uint8_t bits);

#endif // CONFIG_H