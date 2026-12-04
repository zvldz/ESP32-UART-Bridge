// SBUS generator for Wokwi regression tests: sends a 25-byte SBUS frame every
// 14 ms on TX (100000 baud; Wokwi's UART model is byte-level, so the 8E2 and
// line inversion of the receiving ESP32 UART do not need to be emulated here).
// Controls (diagram attrs / scenario set-control):
//   value   - raw 11-bit value written to all 16 channels (172..1811)
//   enabled - 1 = transmit, 0 = silent (simulates a source failure)
//   failsafe - 1 = keep transmitting with the SBUS failsafe flag set
//              (receiver alive, radio link lost)
#include "wokwi-api.h"
#include <stdlib.h>
#include <string.h>

#define SBUS_FRAME_SIZE   25
#define SBUS_PERIOD_US    14000

typedef struct {
    uart_dev_t uart;
    uint32_t value_attr;
    uint32_t enabled_attr;
    uint32_t failsafe_attr;
    uint8_t frame[SBUS_FRAME_SIZE];
} chip_state_t;

// Pack 16 x 11-bit channels little-endian into data[0..21]
static void pack_channels(uint8_t* data, uint16_t value) {
    memset(data, 0, 22);
    for (int ch = 0; ch < 16; ch++) {
        for (int b = 0; b < 11; b++) {
            if (value & (1u << b)) {
                int pos = ch * 11 + b;
                data[pos / 8] |= (uint8_t)(1u << (pos % 8));
            }
        }
    }
}

// UART callbacks: documented as optional, but provide both (as Wokwi's own
// examples do) so the runtime never has to dispatch a null callback
static void on_uart_rx(void* user_data, uint8_t byte) { (void)user_data; (void)byte; }
static void on_uart_write_done(void* user_data) { (void)user_data; }

static void on_tick(void* user_data) {
    chip_state_t* chip = (chip_state_t*)user_data;
    if (!attr_read(chip->enabled_attr)) return;

    chip->frame[0] = 0x0F;                                   // Start byte
    pack_channels(&chip->frame[1], (uint16_t)attr_read(chip->value_attr));
    chip->frame[23] = attr_read(chip->failsafe_attr) ? 0x08 : 0x00;  // Flags: failsafe bit
    chip->frame[24] = 0x00;                                  // End byte
    uart_write(chip->uart, chip->frame, SBUS_FRAME_SIZE);
}

void chip_init(void) {
    chip_state_t* chip = (chip_state_t*)malloc(sizeof(chip_state_t));
    chip->value_attr = attr_init("value", 992);
    chip->enabled_attr = attr_init("enabled", 1);
    chip->failsafe_attr = attr_init("failsafe", 0);

    // A real RX pin is required: with rx = NO_PIN (allowed by the docs) the
    // UART silently never transmits and uart_write stops chip_init
    const uart_config_t uart_config = {
        .tx = pin_init("TX", INPUT_PULLUP),
        .rx = pin_init("RX", INPUT),
        .baud_rate = 100000,
        .rx_data = on_uart_rx,
        .write_done = on_uart_write_done,
        .user_data = chip,
    };
    chip->uart = uart_init(&uart_config);

    const timer_config_t timer_config = {
        .callback = on_tick,
        .user_data = chip,
    };
    timer_t timer = timer_init(&timer_config);
    timer_start(timer, SBUS_PERIOD_US, true);
}
