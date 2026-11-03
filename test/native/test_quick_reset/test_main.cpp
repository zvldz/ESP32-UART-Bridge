// Native tests: MiniKit quick-reset detection (3 RESET presses within 3 s of
// boot force temporary AP mode). Each "boot" is a fresh copy of
// quick_reset.cpp in its own namespace (fresh statics), while the NVS stub
// keeps its contents across boots like real flash.
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <Preferences.h>
#include <esp_system.h>
#include "quick_reset.h"
#include "reset_reason.h"  // before the namespaced copies (include guard)

#define BOARD_MINIKIT_ESP32
namespace a1 {
#include "quick_reset.cpp"
}
namespace a2 {
#include "quick_reset.cpp"
}
namespace a3 {
#include "quick_reset.cpp"
}
namespace b1 {
#include "quick_reset.cpp"
}
namespace b2 {
#include "quick_reset.cpp"
}
namespace b3 {
#include "quick_reset.cpp"
}
namespace c1 {
#include "quick_reset.cpp"
}
namespace c2 {
#include "quick_reset.cpp"
}
namespace d1 {
#include "quick_reset.cpp"
}
namespace d2 {
#include "quick_reset.cpp"
}
namespace d3 {
#include "quick_reset.cpp"
}

Config config;
DeviceStatistics g_deviceStats;

void setUp() {
    test_nvs_storage().clear();
    test_reset_reason() = ESP_RST_POWERON;
}
void tearDown() {}

static long long nvs_uptime() { return test_nvs_storage()["quickreset/uptime"]; }

// Boot sequence as main.cpp drives it: init at power-up, uptime writes after
// config load and LED init, at the end of setup(), then every 100 ms in loop()
// until runMs
#define RUN_BOOT(ns, setupEndMs, runMs)                                \
    do {                                                               \
        test_set_millis(0);                                            \
        ns::quickResetInit();                                          \
        test_set_millis(500);  ns::quickResetUpdateUptime();           \
        test_set_millis(1500); ns::quickResetUpdateUptime();           \
        test_set_millis(setupEndMs); ns::quickResetUpdateUptime();     \
        for (uint32_t t = (setupEndMs) + 100; t <= (runMs); t += 100) { \
            test_set_millis(t); ns::quickResetUpdateUptime();          \
        }                                                              \
    } while (0)

void test_three_quick_resets_force_network_mode() {
    RUN_BOOT(a1, 2000, 2000);       // RESET at 2 s
    RUN_BOOT(a2, 2000, 2000);       // RESET at 2 s
    test_set_millis(0);
    a3::quickResetInit();
    TEST_ASSERT_TRUE(a3::quickResetDetected());
}

void test_long_sessions_with_slow_setup_are_not_quick_S7_004() {
    // setup() ends at 7.7 s (past the 3.5 s window, e.g. WiFi init), the
    // device then runs for a minute before each RESET
    RUN_BOOT(b1, 7700, 60000);
    TEST_ASSERT_TRUE(nvs_uptime() >= 3000);
    RUN_BOOT(b2, 7700, 60000);
    test_set_millis(0);
    b3::quickResetInit();
    TEST_ASSERT_FALSE(b3::quickResetDetected());
}

void test_millis_wrap_does_not_reopen_the_window_S7_004() {
    RUN_BOOT(c1, 2000, 10000);
    long long stored = nvs_uptime();
    TEST_ASSERT_TRUE(stored >= 3000);
    // 49.7 days later millis() wraps, loop() keeps calling the update and
    // RESET is pressed 1 s after the wrap
    for (uint32_t t = 0; t <= 1000; t += 100) {
        test_set_millis(t);
        c1::quickResetUpdateUptime();
    }
    TEST_ASSERT_EQUAL(stored, nvs_uptime());
    test_set_millis(0);
    c2::quickResetInit();
    TEST_ASSERT_FALSE(c2::quickResetDetected());
}

void test_resets_before_first_uptime_write_count_as_quick_S7_005() {
    // Brisk presses: every boot is cut off right after quickResetInit(),
    // before main.cpp's first uptime write
    test_set_millis(0); d1::quickResetInit();
    test_set_millis(0); d2::quickResetInit();
    test_set_millis(0); d3::quickResetInit();
    TEST_ASSERT_TRUE(d3::quickResetDetected());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_three_quick_resets_force_network_mode);
    RUN_TEST(test_long_sessions_with_slow_setup_are_not_quick_S7_004);
    RUN_TEST(test_millis_wrap_does_not_reopen_the_window_S7_004);
    RUN_TEST(test_resets_before_first_uptime_write_count_as_quick_S7_005);
    return UNITY_END();
}
