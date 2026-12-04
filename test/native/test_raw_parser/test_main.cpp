// Native tests: RawParser - the emergency timeout must be 15 ms (parse()
// receives millis()), so a steady stream that never pauses long enough for the
// idle timeouts is still flushed in short chunks.
#include "../stubs/stubs.cpp"

#include <unity.h>
#include "protocols/packet_memory_pool.h"
#include "protocols/raw_parser.h"

Config config;
DeviceStatistics g_deviceStats;

static CircularBuffer* buf = nullptr;
static RawParser* parser = nullptr;

void setUp() {
    test_set_millis(1000);
    buf = new CircularBuffer();
    buf->init(2048);
    parser = new RawParser();
}

void tearDown() {
    delete parser;
    delete buf;
}

// One parse() call at the current fake time; returns the flushed byte count
static size_t parse_once() {
    ParseResult r = parser->parse(buf, millis());
    size_t n = r.count ? r.packets[0].size : 0;
    if (r.bytesConsumed) buf->consume(r.bytesConsumed);
    r.free();
    return n;
}

void test_emergency_flush_after_15ms_S6_007() {
    // 100 bytes (too big for the small/medium idle timeouts) followed by a byte
    // every 2 ms: the gap never reaches the 5 ms "natural boundary" timeout
    uint8_t data[100] = {0};
    buf->write(data, sizeof(data));
    TEST_ASSERT_EQUAL(0, parse_once());            // t=0: buffer timing starts

    size_t flushed = 0;
    uint32_t flushedAtMs = 0;
    for (uint32_t t = 2; t <= 100 && !flushed; t += 2) {
        test_advance_millis(2);
        buf->write(data, 1);
        flushed = parse_once();
        flushedAtMs = t;
    }
    TEST_ASSERT_GREATER_THAN(0, flushed);
    TEST_ASSERT_LESS_OR_EQUAL(20, flushedAtMs);    // 15 ms, not 15 s
    TEST_ASSERT_GREATER_OR_EQUAL(14, flushedAtMs); // ... and not earlier
}

void test_average_chunk_is_a_real_average_S6_023() {
    ProtocolStats stats;
    parser->setStats(&stats);
    uint8_t data[30] = {0};
    const size_t sizes[] = {10, 20, 30};
    for (size_t sz : sizes) {
        buf->write(data, sz);
        test_advance_millis(100);          // past the idle timeouts
        parse_once();
        test_advance_millis(100);
        TEST_ASSERT_GREATER_THAN(0, parse_once() + 1);
    }
    TEST_ASSERT_EQUAL(3, stats.packetsTransmitted);
    TEST_ASSERT_EQUAL(20, stats.avgPacketSize);
    TEST_ASSERT_EQUAL(10, stats.minPacketSize);
    TEST_ASSERT_EQUAL(30, stats.maxPacketSize);
}

void test_average_survives_huge_sample_count_S6_023() {
    ProtocolStats stats;
    stats.avgPacketSize = 50;
    stats.sizeSamples = 100000000;         // product with 50 exceeds 32 bits
    stats.updatePacketSize(50);
    TEST_ASSERT_EQUAL(50, stats.avgPacketSize);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_emergency_flush_after_15ms_S6_007);
    RUN_TEST(test_average_chunk_is_a_real_average_S6_023);
    RUN_TEST(test_average_survives_huge_sample_count_S6_023);
    return UNITY_END();
}
