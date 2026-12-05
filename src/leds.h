#ifndef LEDS_H
#define LEDS_H

#include "types.h"

// LED timing constants
#define LED_DATA_FLASH_MS      50    // Data activity flash duration
#define LED_BUTTON_FLASH_MS    100   // Button click feedback duration
#define LED_WIFI_RESET_BLINK_MS 100  // WiFi reset rapid blink interval
#define LED_WIFI_SEARCH_BLINK_MS 2000 // Orange slow blink for WiFi searching
#define LED_WIFI_ERROR_BLINK_MS  500  // Fast blink for WiFi errors
#define LED_BT_CONNECTED_BLINK_MS 500 // Bluetooth connected blink interval (MiniKit)

// Single-color LED patterns for BLE modes
#define LED_BLE_FAST_BLINK_MS 150     // Fast blink for BLE only mode

// LED colors for Device 3
#define COLOR_MAGENTA   0xFF00FF  // Device 3 TX
#define COLOR_YELLOW    0xFFFF00  // Device 3 RX (Bridge mode)

// LED colors - WiFi Client mode
#define COLOR_ORANGE    0xFF8000  // Client mode connected
#define COLOR_RED       0xFF0000  // Client mode error

// Activity type for LED color selection
enum ActivityType {
  ACTIVITY_NONE = 0,      // No activity
  ACTIVITY_UART_RX,       // Blue - data from device
  ACTIVITY_USB_RX,        // Green - data from computer
  ACTIVITY_BOTH,          // Cyan - bidirectional data
  ACTIVITY_DEVICE3_TX,    // Magenta - Device 3 TX
  ACTIVITY_DEVICE3_RX,    // Yellow - Device 3 RX
  ACTIVITY_DEVICE3_BOTH   // Orange - Device 3 bidirectional
};

// LED control interface
void leds_init();
void led_set_mode(LedMode mode);
void led_set_wifi_mode(LedMode wifiMode);  // Coordinates WiFi+BLE combined modes
#if defined(BLE_ENABLED)
void led_set_ble_active(bool active);       // Coordinates WiFi+BLE combined modes
#endif
void led_process_updates();
void led_notify_uart_rx();
void led_notify_usb_rx();
void led_notify_device3_tx();
void led_notify_device3_rx();
void led_rapid_blink(int count, int delay_ms);
void led_blink_click_feedback(int clickCount);

// GNSS jamming status from Quectel $PQTMJAMMINGSTATUS (0 = unknown, 1 = OK,
// 2 = warning, 3 = critical). A fresh status 1..3 takes over the RGB LED:
// 1 green, 2 yellow, 3 red blinking; the normal indication comes back when
// no status arrives for GNSS_JAM_STATUS_TIMEOUT_MS
#define GNSS_JAM_STATUS_TIMEOUT_MS 5000
void led_set_jamming_status(uint8_t status);
// Last status still fresh, or -1 (none / stale)
int led_get_jamming_status();

#endif // LEDS_H