// Native tests: board pin macros in defines.h. The supported boards keep their
// pins, and a custom board env (platformio_local*.ini) overrides any of them with
// -D flags. defines.h is included once per board / override set; snapshot.h
// records the macros and clears them before the next include.
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <string.h>

struct BoardPins {
    int d1Rx, d1Tx, rts, cts, d2Rx, d2Tx, d3Rx, d3Tx, led, bootButton;
    bool ledActiveHigh;
    bool ledSingleColor;
    const char* boardType;
};

// stubs.cpp has already included defines.h (no board defined): clear it first
#define SNAPSHOT_NAME stubsDefault
#include "snapshot.h"

#define BOARD_ESP32_S3_ZERO
#include "defines.h"
#define SNAPSHOT_NAME zero
#include "snapshot.h"

#define BOARD_ESP32_S3_SUPER_MINI
#include "defines.h"
#define SNAPSHOT_NAME supermini
#include "snapshot.h"

#define BOARD_XIAO_ESP32_S3
#include "defines.h"
#define SNAPSHOT_NAME xiao
#include "snapshot.h"

#define BOARD_MINIKIT_ESP32
#include "defines.h"
#define SNAPSHOT_NAME minikit
#include "snapshot.h"

// The CYD env of examples/platformio_local.example.ini
#define BOARD_MINIKIT_ESP32
#define UART_RX_PIN 27
#define UART_TX_PIN 22
#define LED_PIN1 4
#define LED_ACTIVE_LOW
#define BOOT_BUTTON_PIN 0
#include "defines.h"
#define SNAPSHOT_NAME cyd
#include "snapshot.h"

// Every pin overridden on an S3 board
#define BOARD_ESP32_S3_ZERO
#define UART_RX_PIN 1
#define UART_TX_PIN 2
#define RTS_PIN 3
#define CTS_PIN 10
#define DEVICE2_UART_RX_PIN 13
#define DEVICE2_UART_TX_PIN 14
#define DEVICE3_UART_RX_PIN 15
#define DEVICE3_UART_TX_PIN 16
#define LED_PIN1 38
#define BOOT_BUTTON_PIN -1
#include "defines.h"
#define SNAPSHOT_NAME allOverridden
#include "snapshot.h"

void setUp() {}
void tearDown() {}

static void assertPins(const BoardPins& expected, const BoardPins& actual) {
    TEST_ASSERT_EQUAL_INT_MESSAGE(expected.d1Rx, actual.d1Rx, "D1 RX");
    TEST_ASSERT_EQUAL_INT_MESSAGE(expected.d1Tx, actual.d1Tx, "D1 TX");
    TEST_ASSERT_EQUAL_INT_MESSAGE(expected.rts, actual.rts, "RTS");
    TEST_ASSERT_EQUAL_INT_MESSAGE(expected.cts, actual.cts, "CTS");
    TEST_ASSERT_EQUAL_INT_MESSAGE(expected.d2Rx, actual.d2Rx, "D2 RX");
    TEST_ASSERT_EQUAL_INT_MESSAGE(expected.d2Tx, actual.d2Tx, "D2 TX");
    TEST_ASSERT_EQUAL_INT_MESSAGE(expected.d3Rx, actual.d3Rx, "D3 RX");
    TEST_ASSERT_EQUAL_INT_MESSAGE(expected.d3Tx, actual.d3Tx, "D3 TX");
    TEST_ASSERT_EQUAL_INT_MESSAGE(expected.led, actual.led, "LED");
    TEST_ASSERT_EQUAL_INT_MESSAGE(expected.bootButton, actual.bootButton, "BOOT button");
    TEST_ASSERT_EQUAL_MESSAGE(expected.ledActiveHigh, actual.ledActiveHigh, "LED_ACTIVE_HIGH");
    TEST_ASSERT_EQUAL_MESSAGE(expected.ledSingleColor, actual.ledSingleColor, "LED_TYPE_SINGLE_COLOR");
    TEST_ASSERT_EQUAL_STRING(expected.boardType, actual.boardType);
}

void test_zero_pins() {
    assertPins({4, 5, 6, 7, 8, 9, 11, 12, 21, 0, false, false, "ESP32-S3-Zero"}, zero);
}

void test_supermini_pins() {
    assertPins({4, 5, 6, 7, 8, 9, 11, 12, 48, 0, false, false, "ESP32-S3 Super Mini"}, supermini);
}

void test_xiao_pins() {
    assertPins({4, 5, 1, 2, 8, 9, 44, 43, 21, 0, false, true, "XIAO ESP32-S3"}, xiao);
}

void test_minikit_pins() {
    assertPins({4, 5, 18, 19, 8, 9, 16, 17, 2, -1, true, true, "ESP32 MiniKit"}, minikit);
}

// Overridden pins win, the rest keep the MiniKit values; LED_ACTIVE_LOW flips the LED logic
void test_cyd_overrides() {
    assertPins({27, 22, 18, 19, 8, 9, 16, 17, 4, 0, false, true, "ESP32 MiniKit"}, cyd);
}

void test_every_pin_overridable() {
    assertPins({1, 2, 3, 10, 13, 14, 15, 16, 38, -1, false, false, "ESP32-S3-Zero"}, allOverridden);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_zero_pins);
    RUN_TEST(test_supermini_pins);
    RUN_TEST(test_xiao_pins);
    RUN_TEST(test_minikit_pins);
    RUN_TEST(test_cyd_overrides);
    RUN_TEST(test_every_pin_overridable);
    return UNITY_END();
}
