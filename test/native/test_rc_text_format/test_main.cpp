// Native tests: RC text line formats (rc_text_format.h) and the SBUS frame
// conversion (sbus_text.h). R2D2 lines are compared byte-for-byte with a
// reference built the way the EdgeTX R2D2 USB-VCP LUA script builds them;
// ESP-Bridge lines with the snprintf format the firmware used before.
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <string>
#include <climits>
#include <stdio.h>

#include "protocols/rc_text_format.h"
#include "protocols/sbus_text.h"

void setUp() {}
void tearDown() {}

// r2d2-usb-vcp.lua sendChannels():
//   data = "$"; for i = 1, 24 do data = data .. value[i] .. "," end; serialWrite(data .. "\r\n")
// with value = getOutputValue() (EdgeTX raw, -1024..+1024 at 100 %)
static std::string luaR2D2Line(const int* raw24) {
    std::string data = "$";
    for (int i = 0; i < 24; i++) data += std::to_string(raw24[i]) + ",";
    return data + "\r\n";
}

// The ESP-Bridge line as the firmware formatted it with snprintf
static std::string snprintfEspLine(const int* us) {
    char b[200];
    snprintf(b, sizeof(b), "RC %d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\r\n",
             us[0], us[1], us[2], us[3], us[4], us[5], us[6], us[7],
             us[8], us[9], us[10], us[11], us[12], us[13], us[14], us[15]);
    return b;
}

static std::string format(const int* us, uint8_t fmt) {
    char buf[RC_TEXT_BUFFER_SIZE];
    size_t n = formatRcText(us, fmt, buf, sizeof(buf));
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_EQUAL(strlen(buf), n);              // null-terminated at the returned length
    return std::string(buf, n);
}

// SBUS frame with the 16 channels packed as 11-bit LSB-first values
static void sbusFrame(uint8_t* f, const uint16_t* ch) {
    memset(f, 0, 25);
    f[0] = 0x0F;
    for (int i = 0; i < 16; i++) {
        for (int b = 0; b < 11; b++) {
            if (ch[i] & (1u << b)) {
                uint32_t pos = (uint32_t)i * 11 + b;
                f[1 + pos / 8] |= (uint8_t)(1u << (pos % 8));
            }
        }
    }
}

// --- R2D2 ---

void test_r2d2_center_matches_lua() {
    int us[16];
    for (int i = 0; i < 16; i++) us[i] = 1500;
    int raw[24] = {0};
    TEST_ASSERT_EQUAL_STRING(luaR2D2Line(raw).c_str(), format(us, RC_TEXT_R2D2).c_str());
    TEST_ASSERT_EQUAL_STRING("$0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,\r\n",
                             format(us, RC_TEXT_R2D2).c_str());
}

void test_r2d2_mixed_values_match_lua() {
    const int us[16] = {988, 2012, 1500, 1000, 2000, 1250, 1751, 1499,
                        1501, 1100, 1900, 988, 2012, 1234, 1766, 1500};
    int raw[24] = {0};
    for (int i = 0; i < 16; i++) raw[i] = (us[i] - 1500) * 2;   // fields 17-24 stay 0
    std::string line = format(us, RC_TEXT_R2D2);
    TEST_ASSERT_EQUAL_STRING(luaR2D2Line(raw).c_str(), line.c_str());
    TEST_ASSERT_EQUAL_STRING("$-1024,1024,0,", line.substr(0, 14).c_str());
}

void test_r2d2_has_24_fields_and_trailing_comma() {
    int us[16];
    for (int i = 0; i < 16; i++) us[i] = 1000 + i * 60;
    std::string line = format(us, RC_TEXT_R2D2);
    TEST_ASSERT_EQUAL('$', line[0]);
    TEST_ASSERT_EQUAL_STRING(",\r\n", line.substr(line.size() - 3).c_str());
    size_t commas = 0;
    for (char c : line) commas += (c == ',');
    TEST_ASSERT_EQUAL(24, commas);
}

// Extended limits (EdgeTX outputs up to +-1536) and out-of-range input pass through
void test_r2d2_values_beyond_100_percent_not_clamped() {
    int us[16];
    for (int i = 0; i < 16; i++) us[i] = 1500;
    us[0] = 2268;   // +1536
    us[1] = 732;    // -1536
    us[2] = 0;      // -3000
    std::string line = format(us, RC_TEXT_R2D2);
    TEST_ASSERT_EQUAL_STRING("$1536,-1536,-3000,0,", line.substr(0, 20).c_str());
}

void test_widest_values_fit_the_buffer() {
    int us[16];
    for (int i = 0; i < 16; i++) us[i] = INT_MIN / 2 + 1500;  // raw = INT_MIN: 11 chars
    std::string line = format(us, RC_TEXT_R2D2);
    TEST_ASSERT_TRUE(line.size() < RC_TEXT_BUFFER_SIZE);
    TEST_ASSERT_EQUAL_STRING("$-2147483648,", line.substr(0, 13).c_str());
    for (int i = 0; i < 16; i++) us[i] = INT_MIN;
    TEST_ASSERT_TRUE(format(us, RC_TEXT_ESP_BRIDGE).size() < RC_TEXT_BUFFER_SIZE);
}

void test_small_buffer_rejected() {
    int us[16];
    for (int i = 0; i < 16; i++) us[i] = 1500;
    char buf[RC_TEXT_BUFFER_SIZE - 1];
    TEST_ASSERT_EQUAL(0, formatRcText(us, RC_TEXT_R2D2, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL(0, formatRcText(us, RC_TEXT_ESP_BRIDGE, buf, sizeof(buf)));
}

// --- ESP-Bridge (unchanged format) ---

void test_esp_bridge_matches_previous_snprintf_format() {
    const int sets[3][16] = {
        {1500, 1500, 1500, 1500, 1500, 1500, 1500, 1500, 1500, 1500, 1500, 1500, 1500, 1500, 1500, 1500},
        {988, 2012, 1000, 2000, 881, 2159, 1234, 1766, 1501, 1499, 1100, 1900, 988, 2012, 1500, 1500},
        {0, 9, 10, 99, 100, 999, 1000, 9999, 10000, 65535, -1, -1500, 1, 2, 3, 4},
    };
    for (auto& us : sets) {
        TEST_ASSERT_EQUAL_STRING(snprintfEspLine(us).c_str(), format(us, RC_TEXT_ESP_BRIDGE).c_str());
    }
}

void test_unknown_format_falls_back_to_esp_bridge() {
    int us[16];
    for (int i = 0; i < 16; i++) us[i] = 1500;
    TEST_ASSERT_EQUAL_STRING(format(us, RC_TEXT_ESP_BRIDGE).c_str(), format(us, 7).c_str());
}

// --- SBUS frame conversion ---

void test_sbus_frame_to_r2d2() {
    uint16_t ch[16];
    for (int i = 0; i < 16; i++) ch[i] = 992;     // 1500 us
    ch[0] = 172;                                  // 988 us  -> -1024
    ch[1] = 1811;                                 // 2012 us -> +1024
    uint8_t f[25];
    sbusFrame(f, ch);
    char buf[SBUS_TEXT_BUFFER_SIZE];
    size_t n = sbusFrameToText(f, RC_TEXT_R2D2, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("$-1024,1024,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,\r\n", buf);
    TEST_ASSERT_EQUAL(strlen(buf), n);
}

void test_sbus_frame_to_esp_bridge() {
    uint16_t ch[16];
    for (int i = 0; i < 16; i++) ch[i] = 992;
    ch[0] = 172;
    ch[1] = 1811;
    uint8_t f[25];
    sbusFrame(f, ch);
    char buf[SBUS_TEXT_BUFFER_SIZE];
    sbusFrameToText(f, RC_TEXT_ESP_BRIDGE, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("RC 988,2012,1500,1500,1500,1500,1500,1500,"
                             "1500,1500,1500,1500,1500,1500,1500,1500\r\n", buf);
}

void test_sbus_frame_without_start_byte_rejected() {
    uint8_t f[25] = {0};
    char buf[SBUS_TEXT_BUFFER_SIZE];
    TEST_ASSERT_EQUAL(0, sbusFrameToText(f, RC_TEXT_R2D2, buf, sizeof(buf)));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_r2d2_center_matches_lua);
    RUN_TEST(test_r2d2_mixed_values_match_lua);
    RUN_TEST(test_r2d2_has_24_fields_and_trailing_comma);
    RUN_TEST(test_r2d2_values_beyond_100_percent_not_clamped);
    RUN_TEST(test_widest_values_fit_the_buffer);
    RUN_TEST(test_small_buffer_rejected);
    RUN_TEST(test_esp_bridge_matches_previous_snprintf_format);
    RUN_TEST(test_unknown_format_falls_back_to_esp_bridge);
    RUN_TEST(test_sbus_frame_to_r2d2);
    RUN_TEST(test_sbus_frame_to_esp_bridge);
    RUN_TEST(test_sbus_frame_without_start_byte_rejected);
    return UNITY_END();
}
