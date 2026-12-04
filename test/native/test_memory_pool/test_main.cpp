// Native tests: MemoryPool / PacketMemoryPool (exhaustion fallback, double
// free detection from audit finding S2-008, heap-fallback routing, and the
// ParsedPacket free contract).
#include "../stubs/stubs.cpp"

#include <unity.h>
#include "protocols/packet_memory_pool.h"

void test_logs_clear();
bool test_logs_contain(const char* substr);

void setUp() {
    test_set_millis(1000);
    test_logs_clear();
}

void tearDown() {}

void test_pool_allocate_and_release() {
    MemoryPool<64, 4> pool;
    uint8_t* a = pool.allocate();
    uint8_t* b = pool.allocate();
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_NOT_NULL(b);
    TEST_ASSERT_TRUE(a != b);
    TEST_ASSERT_EQUAL(2, pool.getAllocCount());

    TEST_ASSERT_TRUE(pool.deallocate(a));
    TEST_ASSERT_TRUE(pool.deallocate(b));
    TEST_ASSERT_EQUAL(2, pool.getFreeCount());
}

void test_pool_exhaustion_returns_null() {
    MemoryPool<64, 2> pool;
    uint8_t* a = pool.allocate();
    uint8_t* b = pool.allocate();
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_NOT_NULL(b);
    TEST_ASSERT_NULL(pool.allocate());
    TEST_ASSERT_EQUAL(1, pool.getFailCount());
    pool.deallocate(a);
    TEST_ASSERT_NOT_NULL(pool.allocate());  // Freed block is reusable
    pool.deallocate(b);
}

void test_pool_double_free_leaves_state_untouched() {
    // S2-008: a detected double free must not corrupt counters or mark the
    // block free twice; the pointer stays pool-owned (returns true)
    MemoryPool<64, 2> pool;
    uint8_t* a = pool.allocate();
    TEST_ASSERT_TRUE(pool.deallocate(a));
    uint32_t freesBefore = pool.getFreeCount();

    TEST_ASSERT_TRUE(pool.deallocate(a));  // Double free

    TEST_ASSERT_EQUAL(freesBefore, pool.getFreeCount());  // Counter untouched
    TEST_ASSERT_TRUE(test_logs_contain("double free"));
}

void test_pool_rejects_foreign_pointer() {
    MemoryPool<64, 2> pool;
    uint8_t heapBlock[64];
    TEST_ASSERT_FALSE(pool.deallocate(heapBlock));  // Caller must free it
}

void test_packet_pool_size_routing() {
    PacketMemoryPool* pp = PacketMemoryPool::getInstance();
    size_t allocated = 0;

    uint8_t* small = pp->allocate(10, allocated);
    TEST_ASSERT_NOT_NULL(small);
    TEST_ASSERT_EQUAL(64, allocated);
    pp->deallocate(small, allocated);

    uint8_t* mav = pp->allocate(280, allocated);
    TEST_ASSERT_NOT_NULL(mav);
    TEST_ASSERT_EQUAL(288, allocated);
    pp->deallocate(mav, allocated);

    // Oversized: heap fallback keeps the requested size
    uint8_t* big = pp->allocate(600, allocated);
    TEST_ASSERT_NOT_NULL(big);
    TEST_ASSERT_EQUAL(600, allocated);
    pp->deallocate(big, allocated);
}

void test_parsed_packet_duplicate_and_free() {
    uint8_t src[25];
    for (size_t i = 0; i < sizeof(src); i++) src[i] = (uint8_t)i;

    ParsedPacket p = {};
    p.data = src;
    p.size = sizeof(src);
    p.allocSize = 0;  // Borrowed buffer sentinel
    p.pool = nullptr;

    ParsedPacket copy = p.duplicate();
    TEST_ASSERT_NOT_NULL(copy.data);
    TEST_ASSERT_TRUE(copy.data != src);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(src, copy.data, sizeof(src));
    TEST_ASSERT_NOT_NULL(copy.pool);

    copy.free();
    TEST_ASSERT_NULL(copy.data);
    TEST_ASSERT_EQUAL(0, copy.size);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_pool_allocate_and_release);
    RUN_TEST(test_pool_exhaustion_returns_null);
    RUN_TEST(test_pool_double_free_leaves_state_untouched);
    RUN_TEST(test_pool_rejects_foreign_pointer);
    RUN_TEST(test_packet_pool_size_routing);
    RUN_TEST(test_parsed_packet_duplicate_and_free);
    return UNITY_END();
}
