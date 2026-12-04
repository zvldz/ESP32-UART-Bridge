// Native tests: SppTxGate - Bluedroid SPP write flow control (one write in
// flight, congestion from WRITE_EVT/CONG_EVT, stuck-event recovery,
// connection reset) - audit finding S5-022.
#include <unity.h>
#include "bluetooth/spp_tx_gate.h"

static SppTxGate* gate = nullptr;

void setUp() { gate = new SppTxGate(); }
void tearDown() { delete gate; gate = nullptr; }

void test_one_write_in_flight_S5_022() {
    TEST_ASSERT_TRUE(gate->tryAcquire(0));
    TEST_ASSERT_FALSE(gate->tryAcquire(1));          // WRITE_EVT not yet received
    gate->onWriteEvent(true, false);
    TEST_ASSERT_TRUE(gate->tryAcquire(2));
}

void test_congestion_from_write_event_S5_022() {
    TEST_ASSERT_TRUE(gate->tryAcquire(0));
    gate->onWriteEvent(true, true);                   // Sent, channel now congested
    TEST_ASSERT_FALSE(gate->tryAcquire(1));
    TEST_ASSERT_FALSE(gate->tryAcquire(5000));        // Congestion has no timeout
    gate->onCongestionEvent(false);
    TEST_ASSERT_TRUE(gate->tryAcquire(5001));
}

void test_congestion_event_blocks_S5_022() {
    gate->onCongestionEvent(true);
    TEST_ASSERT_FALSE(gate->tryAcquire(0));
    gate->onCongestionEvent(false);
    TEST_ASSERT_TRUE(gate->tryAcquire(1));
}

void test_failed_write_counted() {
    TEST_ASSERT_TRUE(gate->tryAcquire(0));
    gate->onWriteEvent(false, false);
    TEST_ASSERT_EQUAL(1, gate->getFailedWrites());
    TEST_ASSERT_TRUE(gate->tryAcquire(1));
}

void test_cancel_frees_slot() {
    TEST_ASSERT_TRUE(gate->tryAcquire(0));
    gate->cancel();                                   // esp_spp_write rejected locally
    TEST_ASSERT_TRUE(gate->tryAcquire(1));
}

void test_lost_event_recovers_after_timeout() {
    TEST_ASSERT_TRUE(gate->tryAcquire(100));
    TEST_ASSERT_FALSE(gate->tryAcquire(100 + SppTxGate::STUCK_TIMEOUT_MS));
    TEST_ASSERT_TRUE(gate->tryAcquire(101 + SppTxGate::STUCK_TIMEOUT_MS));
    TEST_ASSERT_EQUAL(1, gate->getStuckResets());
}

void test_timeout_across_millis_wrap() {
    TEST_ASSERT_TRUE(gate->tryAcquire(0xFFFFFF00u));
    TEST_ASSERT_FALSE(gate->tryAcquire(0x00000010u)); // 0x110 ms later
    TEST_ASSERT_TRUE(gate->tryAcquire(0xFFFFFF00u + SppTxGate::STUCK_TIMEOUT_MS + 1));
}

void test_reset_on_connection_change() {
    gate->onCongestionEvent(true);
    gate->reset();
    TEST_ASSERT_TRUE(gate->tryAcquire(0));
    gate->reset();                                    // In-flight write of a closed link
    TEST_ASSERT_TRUE(gate->tryAcquire(1));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_one_write_in_flight_S5_022);
    RUN_TEST(test_congestion_from_write_event_S5_022);
    RUN_TEST(test_congestion_event_blocks_S5_022);
    RUN_TEST(test_failed_write_counted);
    RUN_TEST(test_cancel_frees_slot);
    RUN_TEST(test_lost_event_recovers_after_timeout);
    RUN_TEST(test_timeout_across_millis_wrap);
    RUN_TEST(test_reset_on_connection_change);
    return UNITY_END();
}
