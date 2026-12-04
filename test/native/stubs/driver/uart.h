// ESP-IDF UART driver type stub: just the enums the shared config structs
// carry. No driver functions - native tests never touch real UARTs.
#ifndef NATIVE_STUB_DRIVER_UART_H
#define NATIVE_STUB_DRIVER_UART_H

#include <cstdint>

typedef enum {
    UART_DATA_5_BITS = 0x0,
    UART_DATA_6_BITS = 0x1,
    UART_DATA_7_BITS = 0x2,
    UART_DATA_8_BITS = 0x3,
} uart_word_length_t;

typedef enum {
    UART_PARITY_DISABLE = 0x0,
    UART_PARITY_EVEN = 0x2,
    UART_PARITY_ODD = 0x3,
} uart_parity_t;

typedef enum {
    UART_STOP_BITS_1 = 0x1,
    UART_STOP_BITS_1_5 = 0x2,
    UART_STOP_BITS_2 = 0x3,
} uart_stop_bits_t;

typedef enum {
    UART_NUM_0 = 0,
    UART_NUM_1 = 1,
    UART_NUM_2 = 2,
    UART_NUM_MAX,
} uart_port_t;

#endif // NATIVE_STUB_DRIVER_UART_H
