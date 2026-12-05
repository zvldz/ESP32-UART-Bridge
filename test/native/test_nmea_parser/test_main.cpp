// Native tests: NmeaParser - line splitting, checksum validation, resync over
// binary data (UBX) and noise, split / wrapped input, statistics
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <string>
#include <vector>
#include "protocols/packet_memory_pool.h"
#include "protocols/nmea_parser.h"

Config config;
DeviceStatistics g_deviceStats;

static CircularBuffer* buf = nullptr;
static NmeaParser* parser = nullptr;
static ProtocolStats stats;

void setUp() {
    test_set_millis(1000);
    buf = new CircularBuffer();
    buf->init(1024);
    parser = new NmeaParser();
    stats = ProtocolStats();
    parser->setStats(&stats);
}

void tearDown() {
    delete parser;
    delete buf;
}

// Body between '$' and '*' -> full sentence with checksum and terminator
static std::string sentence(const std::string& body, char start = '$', const char* term = "\r\n",
                            bool lowerHex = false) {
    uint8_t cs = 0;
    for (char c : body) cs ^= (uint8_t)c;
    char hex[3];
    snprintf(hex, sizeof(hex), lowerHex ? "%02x" : "%02X", cs);
    return std::string(1, start) + body + "*" + hex + term;
}

static void feed(const std::string& s) {
    buf->write(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

// Parse until no progress; returns the emitted sentences
static std::vector<std::string> drain() {
    std::vector<std::string> out;
    for (int guard = 0; guard < 1000; guard++) {
        ParseResult r = parser->parse(buf, millis());
        for (size_t i = 0; i < r.count; i++) {
            out.emplace_back(reinterpret_cast<const char*>(r.packets[i].data), r.packets[i].size);
        }
        size_t consumed = r.bytesConsumed;
        if (consumed) buf->consume(consumed);
        r.free();
        if (!consumed) break;
    }
    return out;
}

static const char* GGA = "GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,";

void test_valid_sentence_passes_with_terminator() {
    std::string s = sentence(GGA);
    feed(s);
    auto out = drain();
    TEST_ASSERT_EQUAL(1, out.size());
    TEST_ASSERT_EQUAL_STRING(s.c_str(), out[0].c_str());
    TEST_ASSERT_EQUAL(1, stats.packetsDetected);
    TEST_ASSERT_EQUAL(0, stats.detectionErrors);
    TEST_ASSERT_EQUAL(0, buf->available());
}

void test_lf_and_cr_terminators() {
    feed(sentence(GGA, '$', "\n"));
    feed(sentence(GGA, '$', "\r"));
    feed(sentence(GGA, '$', "\r\n"));
    auto out = drain();
    TEST_ASSERT_EQUAL(3, out.size());
}

void test_bad_checksum_dropped() {
    std::string s = sentence(GGA);
    s[s.size() - 3] = (s[s.size() - 3] == '0') ? '1' : '0';  // corrupt a checksum digit
    feed(s);
    auto out = drain();
    TEST_ASSERT_EQUAL(0, out.size());
    TEST_ASSERT_EQUAL(1, stats.detectionErrors);
    TEST_ASSERT_EQUAL(0, buf->available());
}

void test_missing_checksum_dropped() {
    feed(std::string("$") + GGA + "\r\n");
    auto out = drain();
    TEST_ASSERT_EQUAL(0, out.size());
    TEST_ASSERT_EQUAL(1, stats.detectionErrors);
}

void test_lowercase_hex_checksum_accepted() {
    feed(sentence(GGA, '$', "\r\n", true));
    TEST_ASSERT_EQUAL(1, drain().size());
}

void test_ais_sentence_accepted() {
    feed(sentence("AIVDM,1,1,,A,13aEOK?P00PD2wVMdLDRhgvL289?,0", '!'));
    TEST_ASSERT_EQUAL(1, drain().size());
}

void test_binary_before_sentence_skipped_in_one_step() {
    // UBX frame bytes, no '$' / '!' inside
    const uint8_t ubx[] = {0xB5, 0x62, 0x06, 0x01, 0x03, 0x00, 0xF0, 0x05, 0x00, 0xFF, 0x19};
    buf->write(ubx, sizeof(ubx));
    std::string s = sentence(GGA);
    feed(s);

    ParseResult r = parser->parse(buf, millis());
    TEST_ASSERT_EQUAL(0, r.count);
    TEST_ASSERT_EQUAL(sizeof(ubx), r.bytesConsumed);  // whole junk run at once
    buf->consume(r.bytesConsumed);
    r.free();

    auto out = drain();
    TEST_ASSERT_EQUAL(1, out.size());
    TEST_ASSERT_EQUAL_STRING(s.c_str(), out[0].c_str());
    TEST_ASSERT_EQUAL(1, stats.detectionErrors);
}

void test_back_to_back_sentences() {
    feed(sentence(GGA) + sentence("GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W"));
    TEST_ASSERT_EQUAL(2, drain().size());
}

void test_incomplete_sentence_waits() {
    std::string s = sentence(GGA);
    feed(s.substr(0, 20));
    TEST_ASSERT_EQUAL(0, drain().size());
    TEST_ASSERT_EQUAL(20, buf->available());    // nothing consumed
    feed(s.substr(20));
    auto out = drain();
    TEST_ASSERT_EQUAL(1, out.size());
    TEST_ASSERT_EQUAL_STRING(s.c_str(), out[0].c_str());
}

void test_crlf_split_between_writes() {
    std::string s = sentence(GGA, '$', "\r");
    feed(s);
    TEST_ASSERT_EQUAL(0, drain().size());       // lone CR at the end: wait for LF
    feed("\n");
    auto out = drain();
    TEST_ASSERT_EQUAL(1, out.size());
    TEST_ASSERT_EQUAL_STRING((s + "\n").c_str(), out[0].c_str());
    TEST_ASSERT_EQUAL(0, buf->available());
}

void test_overlong_line_dropped_then_resync() {
    feed("$" + std::string(200, 'A'));          // no terminator, no checksum
    std::string s = sentence(GGA);
    feed(s);
    auto out = drain();
    TEST_ASSERT_EQUAL(1, out.size());
    TEST_ASSERT_EQUAL_STRING(s.c_str(), out[0].c_str());
    TEST_ASSERT_GREATER_OR_EQUAL(1, stats.detectionErrors);
}

void test_sentence_across_buffer_wrap() {
    // Move the ring position close to the end so the sentence wraps around
    std::string pad(1000, 'x');
    feed(pad);
    buf->consume(pad.size());
    std::string s = sentence(GGA);
    feed(s);
    auto out = drain();
    TEST_ASSERT_EQUAL(1, out.size());
    TEST_ASSERT_EQUAL_STRING(s.c_str(), out[0].c_str());
}

void test_truncated_sentence_glued_to_next() {
    // Sentence cut off before its checksum and terminator, the next one
    // follows directly: only the broken part is dropped
    std::string s = sentence(GGA);
    feed(std::string("$GPRMC,123519,A,48") + s);
    auto out = drain();
    TEST_ASSERT_EQUAL(1, out.size());
    TEST_ASSERT_EQUAL_STRING(s.c_str(), out[0].c_str());
    TEST_ASSERT_EQUAL(1, stats.detectionErrors);
    TEST_ASSERT_EQUAL(0, buf->available());
}

void test_noise_with_dollar_glued_to_next() {
    // Binary noise containing '$' and no terminator before a sentence
    const uint8_t noise[] = {0xB5, 0x62, 0x24, 0x01, 0x9F, 0x24, 0x33, 0xC8};
    buf->write(noise, sizeof(noise));
    std::string s = sentence(GGA);
    feed(s);
    auto out = drain();
    TEST_ASSERT_EQUAL(1, out.size());
    TEST_ASSERT_EQUAL_STRING(s.c_str(), out[0].c_str());
}

void test_non_printable_rejected_despite_checksum() {
    // Correct checksum over a body with a control byte: still not NMEA
    std::string body = std::string("GPTXT,01,01,02,AB") + '\x01' + "CD";
    feed(sentence(body));
    feed(sentence(std::string("GPTXT,01,01,02,AB") + '\xC8' + "CD"));
    TEST_ASSERT_EQUAL(0, drain().size());
    TEST_ASSERT_EQUAL(2, stats.detectionErrors);
}

extern int test_last_jamming_status;

void test_jamming_status_reaches_led_when_enabled() {
    config.gnssJammingLed = true;
    test_last_jamming_status = -1;
    std::string s = sentence("PQTMJAMMINGSTATUS,1,3");
    feed(s);
    auto out = drain();
    TEST_ASSERT_EQUAL(1, out.size());                       // passed on unchanged
    TEST_ASSERT_EQUAL_STRING(s.c_str(), out[0].c_str());
    TEST_ASSERT_EQUAL(3, test_last_jamming_status);
    feed(sentence("PQTMJAMMINGSTATUS,1,1"));
    drain();
    TEST_ASSERT_EQUAL(1, test_last_jamming_status);
    config.gnssJammingLed = false;
}

void test_jamming_status_ignored_when_disabled_or_invalid() {
    test_last_jamming_status = -1;
    config.gnssJammingLed = false;
    feed(sentence("PQTMJAMMINGSTATUS,1,3"));
    drain();
    TEST_ASSERT_EQUAL(-1, test_last_jamming_status);

    config.gnssJammingLed = true;
    std::string bad = sentence("PQTMJAMMINGSTATUS,1,2");
    bad[bad.size() - 3] ^= 1;                               // broken checksum
    feed(bad);
    feed(sentence("PQTMJAMMINGSTATUS,1,7"));               // out of range
    feed(sentence("PQTMJAMMINGSTATUS,1,22"));              // not one digit
    feed(sentence("PQTMJAMMINGSTATUS,1"));                 // no status field
    feed(sentence(GGA));
    drain();
    TEST_ASSERT_EQUAL(-1, test_last_jamming_status);
    config.gnssJammingLed = false;
}

void test_stats_count_bytes() {
    std::string a = sentence(GGA);
    std::string b = sentence("GPGSA,A,3,04,05,,09,12,,,24,,,,,2.5,1.3,2.1");
    feed(a + b);
    drain();
    TEST_ASSERT_EQUAL(2, stats.packetsDetected);
    TEST_ASSERT_EQUAL(a.size() + b.size(), stats.totalBytes);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_valid_sentence_passes_with_terminator);
    RUN_TEST(test_lf_and_cr_terminators);
    RUN_TEST(test_bad_checksum_dropped);
    RUN_TEST(test_missing_checksum_dropped);
    RUN_TEST(test_lowercase_hex_checksum_accepted);
    RUN_TEST(test_ais_sentence_accepted);
    RUN_TEST(test_binary_before_sentence_skipped_in_one_step);
    RUN_TEST(test_back_to_back_sentences);
    RUN_TEST(test_incomplete_sentence_waits);
    RUN_TEST(test_crlf_split_between_writes);
    RUN_TEST(test_overlong_line_dropped_then_resync);
    RUN_TEST(test_sentence_across_buffer_wrap);
    RUN_TEST(test_truncated_sentence_glued_to_next);
    RUN_TEST(test_noise_with_dollar_glued_to_next);
    RUN_TEST(test_non_printable_rejected_despite_checksum);
    RUN_TEST(test_jamming_status_reaches_led_when_enabled);
    RUN_TEST(test_jamming_status_ignored_when_disabled_or_invalid);
    RUN_TEST(test_stats_count_bytes);
    return UNITY_END();
}
