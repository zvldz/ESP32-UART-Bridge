// Native tests: CrsfParser - CRC8 DVB-S2, framing/resync on raw streams,
// binary passthrough, text formatting of every telemetry type, per-output
// filter bitmask and RC rate limiting.
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <string>
#include <vector>
#include "protocols/packet_memory_pool.h"
#include "protocols/crsf_parser.h"
#include "../../../src/protocols/rc_channels.cpp"

Config config;
DeviceStatistics g_deviceStats;

void test_logs_clear();

// Output that records each sendDirect() payload
class CaptureSender : public PacketSender {
public:
    std::vector<std::string> msgs;
    size_t sendDirect(const uint8_t* d, size_t n) override {
        msgs.emplace_back((const char*)d, n);
        return n;
    }
    void processSendQueue(bool) override {}
    bool isReady() const override { return true; }
    const char* getName() const override { return "Capture"; }
};

static CircularBuffer* buf = nullptr;
static CrsfParser* parser = nullptr;
static CaptureSender* text = nullptr;
static CaptureSender* bin = nullptr;

// [addr][len=type+payload+crc][type][payload...][crc8(type+payload)]
static std::vector<uint8_t> frame(uint8_t type, const std::vector<uint8_t>& payload,
                                  uint8_t addr = CRSF_ADDRESS_FC) {
    std::vector<uint8_t> f;
    f.push_back(addr);
    f.push_back((uint8_t)(payload.size() + 2));
    f.push_back(type);
    f.insert(f.end(), payload.begin(), payload.end());
    f.push_back(crsfCrc8(&f[2], payload.size() + 1));
    return f;
}

static void be16(std::vector<uint8_t>& v, int x) { v.push_back((uint8_t)(x >> 8)); v.push_back((uint8_t)x); }
static void be32(std::vector<uint8_t>& v, int32_t x) {
    v.push_back((uint8_t)(x >> 24)); v.push_back((uint8_t)(x >> 16));
    v.push_back((uint8_t)(x >> 8));  v.push_back((uint8_t)x);
}

static std::vector<uint8_t> rc_payload(uint16_t value) {
    std::vector<uint8_t> p(CRSF_RC_PAYLOAD_SIZE, 0);
    for (int i = 0; i < 16; i++) {
        for (int b = 0; b < 11; b++) {
            if (value & (1u << b)) {
                uint32_t pos = (uint32_t)i * 11 + b;
                p[pos / 8] |= (uint8_t)(1u << (pos % 8));
            }
        }
    }
    return p;
}

static void feed(const std::vector<uint8_t>& f) { TEST_ASSERT_EQUAL(f.size(), buf->write(f.data(), f.size())); }
static void drain() { for (int g = 0; g < 2000 && parser->tryFastProcess(buf, nullptr); g++) {} }

// Feed one telemetry frame and return the single text line it produced
static std::string text_of(uint8_t type, const std::vector<uint8_t>& payload) {
    text->msgs.clear();
    feed(frame(type, payload));
    drain();
    TEST_ASSERT_EQUAL_MESSAGE(1, text->msgs.size(), "expected exactly one text line");
    return text->msgs[0];
}

void setUp() {
    config.rcTextFormat = RC_TEXT_ESP_BRIDGE;
    test_set_millis(10000);
    test_logs_clear();
    buf = new CircularBuffer();
    buf->init(256);
    parser = new CrsfParser();
    text = new CaptureSender();
    bin = new CaptureSender();
    parser->registerTextOutput(text, 0, CRSF_FILTER_ALL);  // 0 = no RC rate limit
    parser->registerBinaryOutput(bin);
}

void tearDown() {
    delete parser; delete buf; delete text; delete bin;
}

// --- Framing ---

void test_crc8_dvb_s2_reference_vector() {
    // CRC-8/DVB-S2 (poly 0xD5) check value for "123456789" is 0xBC
    const uint8_t v[] = {'1','2','3','4','5','6','7','8','9'};
    TEST_ASSERT_EQUAL_HEX8(0xBC, crsfCrc8(v, sizeof(v)));
}

void test_rc_frame_text_binary_and_monitor() {
    auto f = frame(CRSF_TYPE_RC_CHANNELS, rc_payload(992));
    feed(f);
    drain();
    TEST_ASSERT_EQUAL(1, text->msgs.size());
    TEST_ASSERT_EQUAL_STRING("RC 1500,1500,1500,1500,1500,1500,1500,1500,"
                             "1500,1500,1500,1500,1500,1500,1500,1500\r\n", text->msgs[0].c_str());
    TEST_ASSERT_EQUAL(1, bin->msgs.size());                       // Raw frame forwarded as-is
    TEST_ASSERT_EQUAL_MEMORY(f.data(), bin->msgs[0].data(), f.size());
    TEST_ASSERT_EQUAL_UINT16(1500, rcChannels.channels[15]);      // Web monitor updated
    TEST_ASSERT_EQUAL(0, buf->available());
}

void test_crc_error_rejected_then_recovers() {
    auto bad = frame(CRSF_TYPE_RC_CHANNELS, rc_payload(500));
    bad.back() ^= 0xFF;                                           // Corrupt CRC
    feed(bad);
    feed(frame(CRSF_TYPE_RC_CHANNELS, rc_payload(992)));
    drain();
    TEST_ASSERT_EQUAL(1, text->msgs.size());                      // Only the good frame
    TEST_ASSERT_EQUAL(1, bin->msgs.size());                       // Bad frame never forwarded
}

void test_resync_after_garbage() {
    feed({0x12, 0x34, 0x56, 0xC8, 0x99});                         // incl. a false address byte
    feed(frame(CRSF_TYPE_RC_CHANNELS, rc_payload(992)));
    drain();
    TEST_ASSERT_EQUAL(1, text->msgs.size());
}

void test_frame_straddling_ring_wrap() {
    std::vector<uint8_t> junk(230, 0x33);                         // Not a valid address
    feed(junk);
    drain();
    auto f = frame(CRSF_TYPE_RC_CHANNELS, rc_payload(992));      // 26 B across the wrap
    feed(f);
    drain();
    TEST_ASSERT_EQUAL(1, bin->msgs.size());
    TEST_ASSERT_EQUAL_MEMORY(f.data(), bin->msgs[0].data(), f.size());
}

// --- Output routing ---

void test_filter_bitmask_per_output() {
    CaptureSender rcOnly;
    parser->registerTextOutput(&rcOnly, 0, CRSF_FILTER_RC);
    std::vector<uint8_t> bat; be16(bat, 168); be16(bat, 25);
    bat.push_back(0); be16(bat, 1500); bat.push_back(80);         // 3-byte capacity + remaining
    feed(frame(CRSF_TYPE_BATTERY, bat));
    feed(frame(CRSF_TYPE_RC_CHANNELS, rc_payload(992)));
    drain();
    TEST_ASSERT_EQUAL(2, text->msgs.size());                      // ALL filter: both
    TEST_ASSERT_EQUAL(1, rcOnly.msgs.size());                     // RC filter: RC only
    TEST_ASSERT_EQUAL('R', rcOnly.msgs[0][0]);
}

void test_rc_rate_limit_per_output() {
    CaptureSender slow;
    parser->registerTextOutput(&slow, 10, CRSF_FILTER_RC);       // 10 Hz = 100 ms
    for (int i = 0; i < 10; i++) {                                // 10 frames, 20 ms apart
        feed(frame(CRSF_TYPE_RC_CHANNELS, rc_payload(992)));
        drain();
        test_advance_millis(20);
    }
    TEST_ASSERT_EQUAL(10, text->msgs.size());                     // Unlimited output: all
    TEST_ASSERT_EQUAL(2, slow.msgs.size());                       // 180 ms span at 10 Hz: 2
}

void test_rc_frame_r2d2_text() {
    config.rcTextFormat = RC_TEXT_R2D2;
    std::vector<uint8_t> p = rc_payload(992);                     // 1500 us -> raw 0
    std::vector<uint8_t> f = frame(CRSF_TYPE_RC_CHANNELS, p);
    feed(f);
    drain();
    TEST_ASSERT_EQUAL(1, text->msgs.size());
    TEST_ASSERT_EQUAL_STRING("$0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,\r\n", text->msgs[0].c_str());
    TEST_ASSERT_EQUAL(1, bin->msgs.size());                       // Binary outputs unaffected
    TEST_ASSERT_EQUAL_MEMORY(f.data(), bin->msgs[0].data(), f.size());

    text->msgs.clear();
    feed(frame(CRSF_TYPE_RC_CHANNELS, rc_payload(172)));          // 988 us -> raw -1024
    drain();
    TEST_ASSERT_EQUAL_STRING("$-1024,-1024,-1024,-1024,-1024,-1024,-1024,-1024,"
                             "-1024,-1024,-1024,-1024,-1024,-1024,-1024,-1024,"
                             "0,0,0,0,0,0,0,0,\r\n", text->msgs[0].c_str());
}

// The radio-side R2D2 script floods; our R2D2 lines must keep the per-output RC rate
void test_rc_rate_limit_applies_to_r2d2() {
    config.rcTextFormat = RC_TEXT_R2D2;
    CaptureSender slow;
    parser->registerTextOutput(&slow, 10, CRSF_FILTER_RC);       // 10 Hz = 100 ms
    for (int i = 0; i < 500; i++) {                               // 1 s of ELRS at 500 Hz
        feed(frame(CRSF_TYPE_RC_CHANNELS, rc_payload(992)));
        drain();
        test_advance_millis(2);
    }
    TEST_ASSERT_EQUAL(500, text->msgs.size());                    // Unlimited output: all
    // 10 Hz over 998 ms: sends at 0, 100, ... 900 ms, plus the frame at 998 ms that
    // is within the limiter's early slack of the 1000 ms slot
    TEST_ASSERT_TRUE(slow.msgs.size() >= 10 && slow.msgs.size() <= 11);
    for (auto& m : slow.msgs) TEST_ASSERT_EQUAL('$', m[0]);
}

// Telemetry lines keep their format in R2D2 mode (only the RC line changes)
void test_r2d2_mode_keeps_telemetry_lines() {
    config.rcTextFormat = RC_TEXT_R2D2;
    std::vector<uint8_t> bat; be16(bat, 168); be16(bat, 25);
    bat.push_back(0); be16(bat, 1500); bat.push_back(80);
    TEST_ASSERT_EQUAL_STRING("BAT", text_of(CRSF_TYPE_BATTERY, bat).substr(0, 3).c_str());
}

// --- Telemetry text formats ---

void test_format_link_stats() {
    std::vector<uint8_t> p = {70, 72, 100, (uint8_t)(int8_t)-5, 0, 4, 3, 80, 99, 7};
    TEST_ASSERT_EQUAL_STRING("LQ -70,100,-5,4,3,-80,99,7\r\n", text_of(CRSF_TYPE_LINK_STATS, p).c_str());
}

void test_format_battery() {
    std::vector<uint8_t> p; be16(p, 168); be16(p, 25);
    p.push_back(0); be16(p, 1500); p.push_back(80);
    TEST_ASSERT_EQUAL_STRING("BAT 16.8,2.5,1500,80\r\n", text_of(CRSF_TYPE_BATTERY, p).c_str());
}

void test_format_flight_mode() {
    std::vector<uint8_t> p = {'A', 'N', 'G', 'L', 0};
    TEST_ASSERT_EQUAL_STRING("FM ANGL\r\n", text_of(CRSF_TYPE_FLIGHT_MODE, p).c_str());
}

void test_format_gps_positive() {
    // Kyiv: 50.4501, 30.5234
    std::vector<uint8_t> p; be32(p, 504501000); be32(p, 305234000);
    be16(p, 123); be16(p, 9050); be16(p, 1100); p.push_back(12);
    TEST_ASSERT_EQUAL_STRING("GPS 50.4501000,30.5234000,12.3,90.50,100,12\r\n",
                             text_of(CRSF_TYPE_GPS, p).c_str());
}

void test_format_gps_negative_below_one_degree() {
    // London: 51.5074 N, 0.1278 W - longitude between -1 and 0 must keep its sign
    std::vector<uint8_t> p; be32(p, 515074000); be32(p, -1278000);
    be16(p, 0); be16(p, 0); be16(p, 1000); p.push_back(9);
    TEST_ASSERT_EQUAL_STRING("GPS 51.5074000,-0.1278000,0.0,0.00,0,9\r\n",
                             text_of(CRSF_TYPE_GPS, p).c_str());
}

void test_format_attitude_degrees() {
    // CRSF attitude is radians * 10000: pi/2 -> 90.0 deg, -pi/4 -> -45.0 deg
    std::vector<uint8_t> p; be16(p, 15708); be16(p, -7854); be16(p, 0);
    TEST_ASSERT_EQUAL_STRING("ATT 90.0,-45.0,0.0\r\n", text_of(CRSF_TYPE_ATTITUDE, p).c_str());
}

void test_format_attitude_small_negative() {
    // -0.0087 rad = -0.5 deg: sign must survive a zero integer part
    std::vector<uint8_t> p; be16(p, -87); be16(p, 0); be16(p, 0);
    TEST_ASSERT_EQUAL_STRING("ATT -0.5,0.0,0.0\r\n", text_of(CRSF_TYPE_ATTITUDE, p).c_str());
}

void test_format_baro_alt_negative_vario() {
    // 123.4 m (dm + 10000 offset), vario -0.50 m/s
    std::vector<uint8_t> p; be16(p, 10000 + 1234); be16(p, -50);
    TEST_ASSERT_EQUAL_STRING("ALT 123.4,-0.50\r\n", text_of(CRSF_TYPE_BARO_ALT, p).c_str());
}

void test_format_baro_alt_packed_vario_3byte_S6_006() {
    // Betaflight / ArduPilot layout: altitude + int8 log-packed vario.
    // 50 -> 100 * (e^(50*0.026) - 1) = 267 cm/s
    std::vector<uint8_t> p; be16(p, 10000 + 1234); p.push_back(50);
    TEST_ASSERT_EQUAL_STRING("ALT 123.4,2.67\r\n", text_of(CRSF_TYPE_BARO_ALT, p).c_str());
    p.back() = (uint8_t)-50;
    TEST_ASSERT_EQUAL_STRING("ALT 123.4,-2.67\r\n", text_of(CRSF_TYPE_BARO_ALT, p).c_str());
    p.back() = 0;
    TEST_ASSERT_EQUAL_STRING("ALT 123.4,0.00\r\n", text_of(CRSF_TYPE_BARO_ALT, p).c_str());
}

void test_format_baro_alt_altitude_only_S6_006() {
    std::vector<uint8_t> p; be16(p, 10000 - 55);
    TEST_ASSERT_EQUAL_STRING("ALT -5.5,0.00\r\n", text_of(CRSF_TYPE_BARO_ALT, p).c_str());
}

void test_format_baro_alt_metre_resolution_S6_006() {
    // Bit 15 set: the value is whole metres (2500 m), not decimetres
    std::vector<uint8_t> p; be16(p, 0x8000 | 2500); p.push_back(0);
    TEST_ASSERT_EQUAL_STRING("ALT 2500.0,0.00\r\n", text_of(CRSF_TYPE_BARO_ALT, p).c_str());
}

void test_parser_does_not_count_device1_rx_bytes_S6_013() {
    // The UART read path already counts every byte; counting parsed frames again
    // would double the Device 1 RX figure
    g_deviceStats.device1.rxBytes.store(0);
    std::vector<uint8_t> p; be16(p, 10000 + 1234);
    feed(frame(CRSF_TYPE_BARO_ALT, p));
    drain();
    TEST_ASSERT_EQUAL(0, g_deviceStats.device1.rxBytes.load());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_parser_does_not_count_device1_rx_bytes_S6_013);
    RUN_TEST(test_format_baro_alt_packed_vario_3byte_S6_006);
    RUN_TEST(test_format_baro_alt_altitude_only_S6_006);
    RUN_TEST(test_format_baro_alt_metre_resolution_S6_006);
    RUN_TEST(test_crc8_dvb_s2_reference_vector);
    RUN_TEST(test_rc_frame_text_binary_and_monitor);
    RUN_TEST(test_crc_error_rejected_then_recovers);
    RUN_TEST(test_resync_after_garbage);
    RUN_TEST(test_frame_straddling_ring_wrap);
    RUN_TEST(test_filter_bitmask_per_output);
    RUN_TEST(test_rc_rate_limit_per_output);
    RUN_TEST(test_rc_frame_r2d2_text);
    RUN_TEST(test_rc_rate_limit_applies_to_r2d2);
    RUN_TEST(test_r2d2_mode_keeps_telemetry_lines);
    RUN_TEST(test_format_link_stats);
    RUN_TEST(test_format_battery);
    RUN_TEST(test_format_flight_mode);
    RUN_TEST(test_format_gps_positive);
    RUN_TEST(test_format_gps_negative_below_one_degree);
    RUN_TEST(test_format_attitude_degrees);
    RUN_TEST(test_format_attitude_small_negative);
    RUN_TEST(test_format_baro_alt_negative_vario);
    return UNITY_END();
}
