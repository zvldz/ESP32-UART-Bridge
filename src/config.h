#ifndef CONFIG_H
#define CONFIG_H

#include "types.h"

// Current configuration version
#define CURRENT_CONFIG_VERSION 10  // Increased from 9 to 10 for multi-WiFi networks

// Default values
// Device 1 (UART Bridge) command presets (Quectel PQTM), one command per line.
// Local values come from src/uart_cmds_local.h (git-ignored; template:
// src/uart_cmds_local.example.h). Anything it does not define falls back below.
#if __has_include("uart_cmds_local.h")
#include "uart_cmds_local.h"
#endif
#ifndef DEFAULT_AFTERCONNECT_CMDS
#define DEFAULT_AFTERCONNECT_CMDS  "$PQTMCFGRA,W,2*2C"
#endif
#ifndef DEFAULT_SAVE_PARAMS_CMDS
#define DEFAULT_SAVE_PARAMS_CMDS   "$PQTMSAVEPAR*5A"
#endif
#ifndef DEFAULT_RESET_BRIDGE_CMDS
#define DEFAULT_RESET_BRIDGE_CMDS  "$PQTMSRR*4B"
#endif
#ifndef DEFAULT_AFTERCONNECT_AUTO
#define DEFAULT_AFTERCONNECT_AUTO  false
#endif
// Previous After connect default (included $PQTMSAVEPAR): migrated to the new default on load
#define LEGACY_AFTERCONNECT_CMDS   "$PQTMCFGRA,W,2*2C\n$PQTMSAVEPAR*5A"
#define UART_CMDS_MAX_LEN          512
#define DEFAULT_WIFI_TX_POWER   52      // 13dBm (52 * 0.25dBm) - Medium power
#define MAX_WIFI_NETWORKS       5       // Maximum WiFi networks for Client mode

// Configuration management interface
void config_init(Config* config);
void config_load(Config* config);
void config_save(Config* config);
void config_migrate(Config* config);
void config_reset_wifi(Config* config);  // Reset WiFi settings to defaults (AP mode)
bool config_load_from_json(Config* config, const String& jsonString);
String config_to_json(Config* config);
void config_to_json_stream(Print& output, const Config* config);

// Helper functions for string conversion
const char* parity_to_string(uart_parity_t parity);
uart_parity_t string_to_parity(const char* str);
const char* word_length_to_string(uart_word_length_t length);
uart_word_length_t string_to_word_length(uint8_t bits);
const char* stop_bits_to_string(uart_stop_bits_t bits);
uart_stop_bits_t string_to_stop_bits(uint8_t bits);

#endif // CONFIG_H