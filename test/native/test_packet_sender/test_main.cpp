// Native tests: PacketSender queue contracts (willAccept caps, eviction
// until fit from audit finding S4-012, enqueue failure on lock contention,
// drop counting, destructor cleanup).
#include "../stubs/stubs.cpp"

#include <unity.h>
#include "protocols/packet_memory_pool.h"  // Inline ParsedPacket::free/duplicate
#include "protocols/packet_sender.h"

void test_logs_clear();
void test_sem_fail_takes(int count);

// Minimal concrete sender: records what processSendQueue would send
class TestSender : public PacketSender {
public:
    TestSender(size_t maxPackets, size_t maxBytes) : PacketSender(maxPackets, maxBytes) {}

    size_t sendDirect(const uint8_t* data, size_t size) override {
        (void)data;
        return size;
    }

    void processSendQueue(bool bulkMode = false) override {
        (void)bulkMode;
        while (!packetQueue.empty()) {
            QueuedPacket& item = packetQueue.front();
            totalSent++;
            currentQueueBytes -= item.packet.size;
            item.packet.free();
            packetQueue.pop_front();
        }
    }

    bool isReady() const override { return true; }
    const char* getName() const override { return "Test"; }
};

static ParsedPacket make_packet(size_t size) {
    static uint8_t src[600];
    ParsedPacket p = {};
    p.data = src;
    p.size = size;
    p.allocSize = 0;  // Borrowed buffer - enqueue duplicates it via the pool
    p.pool = nullptr;
    return p;
}

void setUp() {
    test_set_millis(1000);
    test_logs_clear();
    test_sem_fail_takes(0);
}

void tearDown() {}

void test_enqueue_and_drain() {
    TestSender s(4, 1024);
    TEST_ASSERT_TRUE(s.enqueue(make_packet(100)));
    TEST_ASSERT_TRUE(s.enqueue(make_packet(100)));
    TEST_ASSERT_EQUAL(2, s.getQueueDepth());
    TEST_ASSERT_EQUAL(200, s.getQueueBytes());

    s.processSendQueue();
    TEST_ASSERT_EQUAL(0, s.getQueueDepth());
    TEST_ASSERT_EQUAL(0, s.getQueueBytes());
    TEST_ASSERT_EQUAL(2, s.getSentCount());
}

void test_packet_cap_evicts_oldest() {
    TestSender s(2, 10000);
    TEST_ASSERT_TRUE(s.enqueue(make_packet(10)));
    TEST_ASSERT_TRUE(s.enqueue(make_packet(20)));
    // Queue full by packet count: the oldest is evicted, the new one enters
    TEST_ASSERT_TRUE(s.enqueue(make_packet(30)));
    TEST_ASSERT_EQUAL(2, s.getQueueDepth());
    TEST_ASSERT_EQUAL(50, s.getQueueBytes());  // 20 + 30 remain
    TEST_ASSERT_EQUAL(1, s.getDroppedCount());
}

void test_byte_cap_is_hard_after_s4_012() {
    // S4-012: evicting ONE small packet must not admit a large packet that
    // still does not fit - eviction loops until willAccept passes
    TestSender s(100, 500);
    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_TRUE(s.enqueue(make_packet(100)));  // 500 bytes total
    }
    TEST_ASSERT_TRUE(s.enqueue(make_packet(400)));

    // 400 fits only after evicting FOUR 100-byte packets
    TEST_ASSERT_TRUE(s.getQueueBytes() <= 500);
    TEST_ASSERT_EQUAL(500, s.getQueueBytes());  // 100 + 400
    TEST_ASSERT_EQUAL(2, s.getQueueDepth());
    TEST_ASSERT_EQUAL(4, s.getDroppedCount());
}

void test_packet_larger_than_cap_is_rejected() {
    TestSender s(100, 300);
    TEST_ASSERT_TRUE(s.enqueue(make_packet(200)));
    // 400 > 300 cap: queue drains trying, packet still rejected
    TEST_ASSERT_FALSE(s.enqueue(make_packet(400)));
    TEST_ASSERT_EQUAL(0, s.getQueueDepth());
    TEST_ASSERT_TRUE(s.getDroppedCount() >= 2);  // Evicted + rejected
}

void test_enqueue_fails_on_lock_contention() {
    TestSender s(4, 1024);
    test_sem_fail_takes(1);  // Next mutex take fails (simulated contention)
    TEST_ASSERT_FALSE(s.enqueue(make_packet(100)));
    TEST_ASSERT_EQUAL(0, s.getQueueDepth());
    TEST_ASSERT_EQUAL(1, s.getDroppedCount());

    // After contention clears, enqueue works again
    TEST_ASSERT_TRUE(s.enqueue(make_packet(100)));
    TEST_ASSERT_EQUAL(1, s.getQueueDepth());
}

void test_will_accept_matches_contract() {
    TestSender s(2, 250);
    TEST_ASSERT_TRUE(s.willAccept(250));
    s.enqueue(make_packet(200));
    TEST_ASSERT_TRUE(s.willAccept(50));
    TEST_ASSERT_FALSE(s.willAccept(51));
    s.enqueue(make_packet(50));
    TEST_ASSERT_FALSE(s.willAccept(1));  // Packet-count cap reached
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_enqueue_and_drain);
    RUN_TEST(test_packet_cap_evicts_oldest);
    RUN_TEST(test_byte_cap_is_hard_after_s4_012);
    RUN_TEST(test_packet_larger_than_cap_is_rejected);
    RUN_TEST(test_enqueue_fails_on_lock_contention);
    RUN_TEST(test_will_accept_matches_contract);
    return UNITY_END();
}
