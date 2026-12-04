// Native tests: config range clamping (audit finding S1-007) - hostile or
// hand-edited JSON values must be caught BEFORE narrowing into uint8_t /
// uint16_t fields, using the same helpers and read-site pattern as
// config.cpp (clamp_u8(doc[...] | (int)default, ...)).
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <ArduinoJson.h>
#include "config_clamps.h"

void test_logs_clear();
bool test_logs_contain(const char* substr);

void setUp() {
    test_set_millis(1000);
    test_logs_clear();
}

void tearDown() {}

void test_clamp_u8_passes_valid_values() {
    TEST_ASSERT_EQUAL_UINT8(44, clamp_u8("x", 44, 8, 80, 60));
    TEST_ASSERT_EQUAL_UINT8(8, clamp_u8("x", 8, 8, 80, 60));
    TEST_ASSERT_EQUAL_UINT8(80, clamp_u8("x", 80, 8, 80, 60));
}

void test_clamp_u8_catches_overflow_before_narrowing() {
    // The S1-007 case: 264 truncated into uint8_t is 8 - "valid"-looking.
    // The clamp sees the wide int and must return the default instead.
    TEST_ASSERT_EQUAL_UINT8(60, clamp_u8("wifi.tx_power", 264, 8, 80, 60));
    TEST_ASSERT_EQUAL_UINT8(60, clamp_u8("wifi.tx_power", -5, 8, 80, 60));
    TEST_ASSERT_TRUE(test_logs_contain("out of range"));
}

void test_clamp_int_range() {
    TEST_ASSERT_EQUAL(14560, clamp_int("port", 14560, 1, 65535, 14560));
    TEST_ASSERT_EQUAL(14560, clamp_int("port", 0, 1, 65535, 14560));
    TEST_ASSERT_EQUAL(14560, clamp_int("port", 70000, 1, 65535, 14560));
    TEST_ASSERT_EQUAL(14560, clamp_int("port", -1, 1, 65535, 14560));
}

void test_clamp_crsf_filter_masks_invalid_bits() {
    TEST_ASSERT_EQUAL_UINT8(CRSF_FILTER_ALL, clamp_crsf_filter("f", -1));
    TEST_ASSERT_EQUAL_UINT8(CRSF_FILTER_ALL, clamp_crsf_filter("f", 0x100));
    TEST_ASSERT_EQUAL_UINT8(0, clamp_crsf_filter("f", 0));
    TEST_ASSERT_EQUAL_UINT8(CRSF_FILTER_ALL, clamp_crsf_filter("f", CRSF_FILTER_ALL));
}

void test_read_site_pattern_on_hostile_json() {
    // End-to-end shape of a config.cpp read site: ArduinoJson `|` keeps the
    // value wide, the clamp validates before any narrowing happens
    JsonDocument doc;
    deserializeJson(doc, R"({"wifi":{"tx_power":264},"device4":{"port":99999}})");

    uint8_t tx_power = clamp_u8("wifi.tx_power", doc["wifi"]["tx_power"] | (int)60, 8, 80, 60);
    uint16_t port = (uint16_t)clamp_int("device4.port", doc["device4"]["port"] | (int)14560, 1, 65535, 14560);

    TEST_ASSERT_EQUAL_UINT8(60, tx_power);   // NOT 8 (264 truncated)
    TEST_ASSERT_EQUAL_UINT16(14560, port);   // NOT 34463 (99999 truncated)
}

void test_read_site_pattern_on_missing_keys() {
    // Missing keys fall back to the default via `|` and pass the clamp clean
    JsonDocument doc;
    deserializeJson(doc, R"({})");

    uint8_t tx_power = clamp_u8("wifi.tx_power", doc["wifi"]["tx_power"] | (int)60, 8, 80, 60);
    TEST_ASSERT_EQUAL_UINT8(60, tx_power);
    TEST_ASSERT_FALSE(test_logs_contain("out of range"));  // No spurious warnings
}

void test_read_site_pattern_on_wrong_type() {
    // A string where a number is expected: `| default` yields the default
    JsonDocument doc;
    deserializeJson(doc, R"({"wifi":{"tx_power":"loud"}})");

    uint8_t tx_power = clamp_u8("wifi.tx_power", doc["wifi"]["tx_power"] | (int)60, 8, 80, 60);
    TEST_ASSERT_EQUAL_UINT8(60, tx_power);
}

void test_baudrate_and_protocol_read_sites_S5_012() {
    // Same read-site pattern as config.cpp for uart.baudrate and
    // protocol.optimization: non-numbers and out-of-range values -> default
    JsonDocument doc;
    deserializeJson(doc, "{\"b0\":0,\"bneg\":-9600,\"bbig\":99000000,\"bstr\":\"abc\",\"bok\":420000,"
                         "\"p9\":9,\"pok\":4}");
    TEST_ASSERT_EQUAL(115200, clamp_int("uart.baudrate", doc["b0"] | 115200, UART_BAUDRATE_MIN, UART_BAUDRATE_MAX, 115200));
    TEST_ASSERT_EQUAL(115200, clamp_int("uart.baudrate", doc["bneg"] | 115200, UART_BAUDRATE_MIN, UART_BAUDRATE_MAX, 115200));
    TEST_ASSERT_EQUAL(115200, clamp_int("uart.baudrate", doc["bbig"] | 115200, UART_BAUDRATE_MIN, UART_BAUDRATE_MAX, 115200));
    TEST_ASSERT_EQUAL(115200, clamp_int("uart.baudrate", doc["bstr"] | 115200, UART_BAUDRATE_MIN, UART_BAUDRATE_MAX, 115200));
    TEST_ASSERT_EQUAL(420000, clamp_int("uart.baudrate", doc["bok"] | 115200, UART_BAUDRATE_MIN, UART_BAUDRATE_MAX, 115200));
    TEST_ASSERT_EQUAL_UINT8(0, clamp_u8("protocol.optimization", doc["p9"] | 0, 0, 4, 0));
    TEST_ASSERT_EQUAL_UINT8(4, clamp_u8("protocol.optimization", doc["pok"] | 0, 0, 4, 0));
}

void test_hostname_rule_S5_019() {
    TEST_ASSERT_TRUE(hostname_is_valid("", 0));                   // Empty = auto-generate
    TEST_ASSERT_TRUE(hostname_is_valid("esp-bridge-A1", 13));
    TEST_ASSERT_FALSE(hostname_is_valid("-esp", 4));
    TEST_ASSERT_FALSE(hostname_is_valid("esp-", 4));
    TEST_ASSERT_FALSE(hostname_is_valid("esp bridge", 10));
    TEST_ASSERT_FALSE(hostname_is_valid("a\"b", 3));             // Would break Content-Disposition
    TEST_ASSERT_FALSE(hostname_is_valid("a\r\nX: y", 7));       // Header injection
    char longName[65];
    memset(longName, 'a', 64);
    longName[64] = 0;
    TEST_ASSERT_TRUE(hostname_is_valid(longName, 63));
    TEST_ASSERT_FALSE(hostname_is_valid(longName, 64));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_clamp_u8_passes_valid_values);
    RUN_TEST(test_clamp_u8_catches_overflow_before_narrowing);
    RUN_TEST(test_clamp_int_range);
    RUN_TEST(test_clamp_crsf_filter_masks_invalid_bits);
    RUN_TEST(test_read_site_pattern_on_hostile_json);
    RUN_TEST(test_read_site_pattern_on_missing_keys);
    RUN_TEST(test_read_site_pattern_on_wrong_type);
    RUN_TEST(test_baudrate_and_protocol_read_sites_S5_012);
    RUN_TEST(test_hostname_rule_S5_019);
    return UNITY_END();
}
