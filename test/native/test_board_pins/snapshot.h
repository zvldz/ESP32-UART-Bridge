// Included right after defines.h: records the board macros of that build into
// SNAPSHOT_NAME, then undefines everything defines.h and the test defined, so the
// next block can include defines.h again for another board / override set.
// No include guard on purpose.

static const BoardPins SNAPSHOT_NAME = {
    UART_RX_PIN, UART_TX_PIN, RTS_PIN, CTS_PIN,
    DEVICE2_UART_RX_PIN, DEVICE2_UART_TX_PIN, DEVICE3_UART_RX_PIN, DEVICE3_UART_TX_PIN,
    LED_PIN1, BOOT_BUTTON_PIN,
#ifdef LED_ACTIVE_HIGH
    true,
#else
    false,
#endif
#ifdef LED_TYPE_SINGLE_COLOR
    true,
#else
    false,
#endif
    BOARD_TYPE_STRING,
};
#undef SNAPSHOT_NAME

// Board selection and overrides set by the test
#undef BOARD_ESP32_S3_ZERO
#undef BOARD_ESP32_S3_SUPER_MINI
#undef BOARD_XIAO_ESP32_S3
#undef BOARD_MINIKIT_ESP32
#undef LED_ACTIVE_LOW

// Everything defines.h defines
#undef DEFINES_H
#undef BOARD_PIN_CTS
#undef BOARD_PIN_D3_RX
#undef BOARD_PIN_D3_TX
#undef BOARD_PIN_LED
#undef BOARD_PIN_RTS
#undef BOARD_TYPE_STRING
#undef BOOT_BUTTON_PIN
#undef CLICK_TIMEOUT
#undef CRASHLOG_FILE_PATH
#undef CRASHLOG_MAX_ENTRIES
#undef CRASHLOG_MAX_FILE_SIZE
#undef CRASHLOG_MIN_HEAP_WARNING
#undef CRASHLOG_UPDATE_INTERVAL_MS
#undef CTS_PIN
#undef DEFAULT_AP_PASSWORD
#undef DEFAULT_AP_SSID
#undef DEVICE2_UART_NOT_AVAILABLE
#undef DEVICE2_UART_RX_PIN
#undef DEVICE2_UART_TX_PIN
#undef DEVICE3_UART_RX_PIN
#undef DEVICE3_UART_TX_PIN
#undef DEVICE_NAME
#undef DEVICE_VERSION
#undef INPUT_BUFFER_SIZE
#undef LED_ACTIVE_HIGH
#undef LED_PIN1
#undef LED_TYPE_SINGLE_COLOR
#undef LOG_BUFFER_SIZE
#undef LOG_DISPLAY_COUNT
#undef RTS_PIN
#undef UART1_TX_RING_SIZE
#undef UART_DMA_TASK_CORE
#undef UART_RX_PIN
#undef UART_TASK_CORE
#undef UART_TASK_PRIORITY
#undef UART_TX_PIN
#undef WEB_TASK_CORE
#undef WEB_TASK_PRIORITY
#undef WIFI_ACTIVATION_CLICKS
#undef WIFI_AP_AUTO_DISABLE_MS
#undef WIFI_TIMEOUT
