// Native tests: CircularBuffer contracts (drop-newest overflow, consume
// clamping, evictOldest stats + generation, consumeIfGeneration protocol
// from audit finding S2-002).
#include "../stubs/stubs.cpp"

#include <unity.h>
#include "circular_buffer.h"

// Log helpers from stubs.cpp
void test_logs_clear();
bool test_logs_contain(const char* substr);

static CircularBuffer* buf = nullptr;

void setUp() {
    test_set_millis(1000);
    test_logs_clear();
    buf = new CircularBuffer();
    buf->init(256);
}

void tearDown() {
    delete buf;
    buf = nullptr;
}

static size_t fill_pattern(size_t n, uint8_t seed = 0) {
    uint8_t tmp[512];
    for (size_t i = 0; i < n && i < sizeof(tmp); i++) tmp[i] = (uint8_t)(seed + i);
    return buf->write(tmp, n);
}

void test_write_read_roundtrip() {
    uint8_t data[5] = {1, 2, 3, 4, 5};
    TEST_ASSERT_EQUAL(5, buf->write(data, 5));
    TEST_ASSERT_EQUAL(5, buf->available());

    auto view = buf->getContiguousForParser(5);
    TEST_ASSERT_EQUAL(5, view.safeLen);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(data, view.ptr, 5);

    buf->consume(5);
    TEST_ASSERT_EQUAL(0, buf->available());
    TEST_ASSERT_EQUAL(5, buf->getStats()->bytesRead);
}

void test_overflow_drops_newest() {
    size_t cap = buf->getCapacity();
    size_t freeSpace = buf->freeSpace();
    size_t written = fill_pattern(freeSpace);
    TEST_ASSERT_EQUAL(freeSpace, written);

    // Buffer full: new data must be dropped (drop-newest contract),
    // existing content untouched
    uint8_t extra[4] = {0xAA, 0xBB, 0xCC, 0xDD};
    size_t w2 = buf->write(extra, 4);
    TEST_ASSERT_EQUAL(0, w2);
    TEST_ASSERT_EQUAL(freeSpace, buf->available());
    TEST_ASSERT_TRUE(buf->getStats()->droppedBytes >= 4);
    TEST_ASSERT_TRUE(buf->getStats()->overflowEvents >= 1);
    (void)cap;
}

void test_consume_clamps_to_available() {
    fill_pattern(10);
    buf->consume(50);  // More than available - must clamp, not corrupt
    TEST_ASSERT_EQUAL(0, buf->available());
    TEST_ASSERT_EQUAL(10, buf->getStats()->bytesRead);
    TEST_ASSERT_TRUE(test_logs_contain("Trying to consume"));
}

void test_evict_oldest_counts_drops_not_reads() {
    fill_pattern(20);
    uint32_t genBefore = buf->getEvictGeneration();

    buf->evictOldest(8);

    TEST_ASSERT_EQUAL(12, buf->available());
    TEST_ASSERT_EQUAL(0, buf->getStats()->bytesRead);       // NOT booked as reads
    TEST_ASSERT_EQUAL(8, buf->getStats()->droppedBytes);    // Booked as drops
    TEST_ASSERT_EQUAL(1, buf->getStats()->overflowEvents);
    TEST_ASSERT_EQUAL(genBefore + 1, buf->getEvictGeneration());
}

void test_consume_if_generation_accepts_when_unchanged() {
    fill_pattern(10);
    uint32_t gen = buf->getEvictGeneration();
    TEST_ASSERT_TRUE(buf->consumeIfGeneration(10, gen));
    TEST_ASSERT_EQUAL(0, buf->available());
    TEST_ASSERT_EQUAL(10, buf->getStats()->bytesRead);
}

void test_consume_if_generation_rejects_after_evict() {
    // S2-002 scenario: reader captured a view, writer evicted in between -
    // the commit must be refused so the reader re-parses instead of
    // consuming bytes it never saw
    fill_pattern(10);
    uint32_t gen = buf->getEvictGeneration();

    buf->evictOldest(4);  // Writer-side eviction invalidates the view

    TEST_ASSERT_FALSE(buf->consumeIfGeneration(10, gen));
    TEST_ASSERT_EQUAL(6, buf->available());  // Nothing consumed by the reject
    TEST_ASSERT_EQUAL(0, buf->getStats()->bytesRead);
}

void test_wraparound_preserves_data() {
    size_t cap = buf->getCapacity();
    // Fill most of the buffer, consume, refill across the wrap point
    fill_pattern(cap - 16);
    buf->consume(cap - 16);
    TEST_ASSERT_EQUAL(0, buf->available());

    uint8_t data[64];
    for (size_t i = 0; i < sizeof(data); i++) data[i] = (uint8_t)(i ^ 0x5A);
    TEST_ASSERT_EQUAL(sizeof(data), buf->write(data, sizeof(data)));

    // Read back across the wrap (two segments at most)
    uint8_t out[64] = {0};
    size_t got = 0;
    while (got < sizeof(data)) {
        size_t want = sizeof(data) - got;
        auto view = buf->getContiguousForParser(want);
        TEST_ASSERT_TRUE(view.safeLen > 0);
        size_t chunk = view.safeLen;
        memcpy(out + got, view.ptr, chunk);
        buf->consume(chunk);
        got += chunk;
    }
    TEST_ASSERT_EQUAL_UINT8_ARRAY(data, out, sizeof(data));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_write_read_roundtrip);
    RUN_TEST(test_overflow_drops_newest);
    RUN_TEST(test_consume_clamps_to_available);
    RUN_TEST(test_evict_oldest_counts_drops_not_reads);
    RUN_TEST(test_consume_if_generation_accepts_when_unchanged);
    RUN_TEST(test_consume_if_generation_rejects_after_evict);
    RUN_TEST(test_wraparound_preserves_data);
    return UNITY_END();
}
