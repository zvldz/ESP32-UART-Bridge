#ifndef DEFINES_H
#define DEFINES_H

/*
===============================================================================
                          ESP32 UART Bridge
===============================================================================

Universal UART to USB bridge with web configuration interface.
Optimized for drone autopilots (ArduPilot, PX4) but works with any UART protocol.

===============================================================================
                           ESP32-S3 Boards
===============================================================================
Hardware: ESP32-S3-Zero / ESP32-S3 Super Mini / XIAO ESP32-S3
- GPIO0: BOOT button (triple-click for WiFi config)
- Device 1 - Main UART:
  - Zero/SuperMini: GPIO4/5 (RX/TX)
  - XIAO: GPIO4/5 (D3/D4 pins)
- RTS/CTS flow control:
  - Zero/SuperMini: GPIO6/7
  - XIAO: GPIO1/2 (D0/D1 pins)
- Device 2 - Secondary UART or USB:
  - Zero/SuperMini: GPIO8/9 (RX/TX)
  - XIAO: GPIO8/9 (D8/D9 pins)
- Device 3 - Logger/Mirror/Bridge UART:
  - Zero/SuperMini: GPIO11/12 (RX/TX)
  - XIAO: GPIO43/44 (D6/D7 pins)
- LED:
  - S3-Zero: GPIO21 (WS2812 RGB)
  - Super Mini: GPIO48 (WS2815 RGB)
  - XIAO: GPIO21 (single-color, inverted)

===============================================================================
                        ESP32 MiniKit (WROOM-32)
===============================================================================
Hardware: ESP32-WROOM-32 based development board
- No BOOT button - use triple RESET for WiFi config (NVS-based detection)
- No native USB peripheral - USB via external CP2104 chip
- No USB Host support (WROOM lacks USB OTG peripheral)
- No PSRAM - limited to ~160KB usable heap
- Device 1 - Main UART (UART1):
  - GPIO4/5 (RX/TX)
- RTS/CTS flow control:
  - GPIO18/19 (GPIO6/7 unavailable - used by SPI flash)
- Device 2 - USB Device only (via CP2104):
  - No UART2 option (GPIO8/9 used by internal SPI flash)
- Device 3 - Secondary UART (UART2):
  - GPIO16/17 (RX/TX)
- LED:
  - GPIO2 (single-color, active HIGH)

===============================================================================
                           Board Differences
===============================================================================
- S3 Zero: USB Host support, WS2812 LED on GPIO21
- S3 Super Mini: No USB Host, WS2815 LED on GPIO48
- XIAO ESP32-S3: USB Host support, single-color LED on GPIO21, compact pinout
- MiniKit: USB Device only (no Host), no UART2 option, no PSRAM,
  single-color LED on GPIO2, triple RESET

===============================================================================

*/

// Ensure multi-core ESP32 only
#if CONFIG_FREERTOS_UNICORE == 1
    #error "This firmware requires a multi-core ESP32. Single-core variants are not supported."
#endif

// Device identification
#define DEVICE_NAME "ESP32 UART Bridge"
#define DEVICE_VERSION "2.30.0-beta2"

// Hardware pins: every pin define below is #ifndef-guarded, so a custom board env can
// override it with -D in build_flags (see examples/platformio_local.example.ini)

// Hardware pins - Device 1 (Main UART)
#ifndef BOOT_BUTTON_PIN
  #if defined(BOARD_MINIKIT_ESP32)
    #define BOOT_BUTTON_PIN     -1   // No BOOT button on MiniKit
  #else
    #define BOOT_BUTTON_PIN     0
  #endif
#endif
#ifndef UART_RX_PIN
  #define UART_RX_PIN         4   // Zero/SuperMini: GPIO4, XIAO: GPIO4 (D3)
#endif
#ifndef UART_TX_PIN
  #define UART_TX_PIN         5   // Zero/SuperMini: GPIO5, XIAO: GPIO5 (D4)
#endif
// Board type verification at compile time
#if defined(BOARD_ESP32_S3_SUPER_MINI) && defined(BOARD_ESP32_S3_ZERO)
  #error "Both BOARD_ESP32_S3_SUPER_MINI and BOARD_ESP32_S3_ZERO are defined - this should not happen"
#endif

// LED pin varies by board. LED_ACTIVE_LOW turns the MiniKit single-color LED logic into LOW=ON
#if defined(BOARD_ESP32_S3_SUPER_MINI)
  #define BOARD_PIN_LED     48  // WS2815 RGB LED on GPIO48 for Super Mini
  #define BOARD_TYPE_STRING "ESP32-S3 Super Mini"
#elif defined(BOARD_XIAO_ESP32_S3)
  #define BOARD_PIN_LED     21  // Single color LED on GPIO21 for XIAO (inverted: LOW=ON)
  #define BOARD_TYPE_STRING "XIAO ESP32-S3"
  #define LED_TYPE_SINGLE_COLOR  // Blink-only mode (no RGB colors)
#elif defined(BOARD_MINIKIT_ESP32)
  #define BOARD_PIN_LED     2   // Single color LED on GPIO2 (normal: HIGH=ON)
  #define BOARD_TYPE_STRING "ESP32 MiniKit"
  #define LED_TYPE_SINGLE_COLOR  // Blink-only mode (no RGB colors)
  #ifndef LED_ACTIVE_LOW
    #define LED_ACTIVE_HIGH      // Normal logic (unlike XIAO which is inverted)
  #endif
  #define DEVICE2_UART_NOT_AVAILABLE  // GPIO used by external USB-UART converter (CP210x/CH340)
#elif defined(BOARD_ESP32_S3_ZERO)
  #define BOARD_PIN_LED     21  // WS2812 RGB LED on GPIO21 for S3-Zero
  #define BOARD_TYPE_STRING "ESP32-S3-Zero"
#else
  #define BOARD_PIN_LED     21  // WS2812 RGB LED on GPIO21 for S3-Zero (default fallback)
  #define BOARD_TYPE_STRING "ESP32-S3-Zero (default)"
  #warning "Board type not specified, defaulting to ESP32-S3-Zero configuration"
#endif
#ifndef LED_PIN1
  #define LED_PIN1          BOARD_PIN_LED
#endif

// RTS/CTS pins vary by board
#if defined(BOARD_XIAO_ESP32_S3)
  #define BOARD_PIN_RTS     1   // XIAO: GPIO1 (D0) - flow control
  #define BOARD_PIN_CTS     2   // XIAO: GPIO2 (D1) - flow control
#elif defined(BOARD_MINIKIT_ESP32)
  #define BOARD_PIN_RTS     18  // MiniKit: GPIO18 - flow control (GPIO6/7 unavailable)
  #define BOARD_PIN_CTS     19  // MiniKit: GPIO19 - flow control
#else
  #define BOARD_PIN_RTS     6   // Zero/SuperMini: GPIO6 - flow control
  #define BOARD_PIN_CTS     7   // Zero/SuperMini: GPIO7 - flow control
#endif
#ifndef RTS_PIN
  #define RTS_PIN             BOARD_PIN_RTS
#endif
#ifndef CTS_PIN
  #define CTS_PIN             BOARD_PIN_CTS
#endif

// Device 2 - Secondary UART pins
#ifndef DEVICE2_UART_RX_PIN
  #define DEVICE2_UART_RX_PIN 8   // Zero/SuperMini: GPIO8, XIAO: GPIO8 (D8)
#endif
#ifndef DEVICE2_UART_TX_PIN
  #define DEVICE2_UART_TX_PIN 9   // Zero/SuperMini: GPIO9, XIAO: GPIO9 (D9)
#endif

// Device 3 - Logger/Mirror/Bridge pins
#if defined(BOARD_XIAO_ESP32_S3)
  #define BOARD_PIN_D3_RX   44  // XIAO: GPIO44 (D7) - UART RX
  #define BOARD_PIN_D3_TX   43  // XIAO: GPIO43 (D6) - UART TX
#elif defined(BOARD_MINIKIT_ESP32)
  #define BOARD_PIN_D3_RX   16  // MiniKit: GPIO16 - standard UART2 RX
  #define BOARD_PIN_D3_TX   17  // MiniKit: GPIO17 - standard UART2 TX
#else
  #define BOARD_PIN_D3_RX   11  // Zero/SuperMini: GPIO11 - used only in Bridge mode
  #define BOARD_PIN_D3_TX   12  // Zero/SuperMini: GPIO12 - used in all modes
#endif
#ifndef DEVICE3_UART_RX_PIN
  #define DEVICE3_UART_RX_PIN BOARD_PIN_D3_RX
#endif
#ifndef DEVICE3_UART_TX_PIN
  #define DEVICE3_UART_TX_PIN BOARD_PIN_D3_TX
#endif

// WiFi settings
#define WIFI_TIMEOUT            1200000 // 20 minutes for button-activated WiFi
#define WIFI_AP_AUTO_DISABLE_MS 300000  // 5 minutes for WIFI_AP_TEMPORARY mode
#define WIFI_ACTIVATION_CLICKS  3
#define CLICK_TIMEOUT           3000    // 3 seconds between clicks

// Default WiFi AP credentials
#define DEFAULT_AP_SSID     "ESP-Bridge"
#define DEFAULT_AP_PASSWORD "12345678"

// Logging system - sized per board/feature memory constraints
#if defined(BOARD_MINIKIT_ESP32)
#define LOG_BUFFER_SIZE     30      // MiniKit: ~160KB heap, tight memory
#define LOG_DISPLAY_COUNT   25
#elif defined(BLE_ENABLED)
#define LOG_BUFFER_SIZE     50      // S3 with BLE: BLE stack uses extra heap
#define LOG_DISPLAY_COUNT   40
#else
#define LOG_BUFFER_SIZE     100     // S3 without BLE
#define LOG_DISPLAY_COUNT   95
#endif

// Crash logging (need move to crashlog)
#define CRASHLOG_MAX_ENTRIES        10                  // Maximum number of crash entries to keep
#define CRASHLOG_FILE_PATH          "/crashlog.json"    // Path to crash log file
#define CRASHLOG_MIN_HEAP_WARNING   15000               // Show warning if heap < 15KB
#define CRASHLOG_UPDATE_INTERVAL_MS 5000                // How often to update RTC variables
#define CRASHLOG_MAX_FILE_SIZE      8192                // Corruption guard: 10 full entries with backtraces are ~4.6 KB

// FreeRTOS priorities for multi-core ESP32
#define UART_TASK_PRIORITY  (configMAX_PRIORITIES - 4)  // Highest priority for UART !!
#define WEB_TASK_PRIORITY   (configMAX_PRIORITIES - 15) // Lower priority for web server

// Core assignments for multi-core ESP32
#define UART_TASK_CORE      0   // Main UART bridge task
#define UART_DMA_TASK_CORE  0   // UART DMA task (same as UART)
#define WEB_TASK_CORE       1   // Web server task

// Input buffer sizes
#if defined(BOARD_MINIKIT_ESP32)
#define INPUT_BUFFER_SIZE 2048  // 2KB for GCS→FC commands (MiniKit: no PSRAM, limited heap)
#else
#define INPUT_BUFFER_SIZE 4096  // 4KB for GCS→FC commands
#endif

// TX ring buffer for UART1 (single-writer: all inputs → one buffer → UART1 TX)
#if defined(BOARD_MINIKIT_ESP32) || defined(BLE_ENABLED)
#define UART1_TX_RING_SIZE 4096 // 4KB for MiniKit/BLE (limited heap)
#else
#define UART1_TX_RING_SIZE 8192 // 8KB for S3 boards
#endif

#endif // DEFINES_H
