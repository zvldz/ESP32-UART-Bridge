// Native tests: Uart1TxService - TX ring drain into a scripted UART mock.
// Covers in-order output across ring wrap, the S4-003 partial-first-segment
// case (must not write segment 2 ahead of segment 1's unsent tail), FIFO
// eviction on enqueue overflow, the RX-only role exemption (S4-005) and the
// bounded mutex wait (S4-014).
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <deque>
#include <vector>
#include "device_types.h"
#include "device_stats.h"
#include "uart/uart1_tx_service.h"
#include "../../../src/uart/uart1_tx_service.cpp"

// Firmware globals the service reaches for (defined in main.cpp / device_stats.cpp)
Config config;
DeviceStatistics g_deviceStats;

void test_logs_clear();
void test_sem_fail_takes(int count);

// UART mock: records written bytes; free TX space is scripted per call so a
// test can emulate the TX ISR draining the FIFO between two availableForWrite()
class MockUart : public UartInterface {
public:
    std::vector<uint8_t> wire;          // Everything that went out, in order
    std::deque<int> freeScript;         // Next availableForWrite() results
    int freeDefault = 4096;             // Used when the script is empty

    int availableForWrite() override {
        if (!freeScript.empty()) {
            int v = freeScript.front();
            freeScript.pop_front();
            lastFree = v;
            return v;
        }
        lastFree = freeDefault;
        return freeDefault;
    }
    size_t write(const uint8_t* buf, size_t size) override {
        // Never accept more than the space the last query reported
        size_t n = size < (size_t)lastFree ? size : (size_t)lastFree;
        wire.insert(wire.end(), buf, buf + n);
        return n;
    }
    size_t write(uint8_t b) override { return write(&b, 1); }

    void begin(const UartConfig&, int8_t, int8_t) override {}
    int available() override { return 0; }
    int read() override { return -1; }
    void flush() override {}
    void end() override {}
    void setRxBufferSize(size_t) override {}

private:
    int lastFree = 4096;
};

static MockUart* uart = nullptr;
static Uart1TxService* svc = nullptr;
static uint8_t nextByte = 0;  // Running sequence so order/loss is checkable

static void enqueue_seq(size_t n) {
    std::vector<uint8_t> buf(n);
    for (size_t i = 0; i < n; i++) buf[i] = nextByte++;
    svc->enqueue(buf.data(), n);
}

// The wire must carry a gapless, in-order run of the sequence starting at 0
static void assert_wire_in_order(size_t expectedLen) {
    TEST_ASSERT_EQUAL(expectedLen, uart->wire.size());
    for (size_t i = 0; i < uart->wire.size(); i++) {
        if (uart->wire[i] != (uint8_t)i) {
            char msg[80];
            snprintf(msg, sizeof(msg), "wire[%zu]=%u expected %u", i, uart->wire[i], (unsigned)(uint8_t)i);
            TEST_FAIL_MESSAGE(msg);
        }
    }
}

void setUp() {
    test_set_millis(1000);
    test_logs_clear();
    test_sem_fail_takes(0);
    config.device1.role = D1_UART1;
    nextByte = 0;
    uart = new MockUart();
    svc = new Uart1TxService();
    // CircularBuffer rounds up to >= 256: the ring is 256 B (255 usable)
    TEST_ASSERT_TRUE(svc->init(uart, 256));
}

void tearDown() {
    delete svc;
    delete uart;
    svc = nullptr;
    uart = nullptr;
}

void test_drains_in_order() {
    enqueue_seq(40);
    svc->processTxQueue();
    assert_wire_in_order(40);
    TEST_ASSERT_EQUAL(0, svc->getQueuedBytes());
}

void test_wrapped_ring_drains_in_order() {
    enqueue_seq(200);
    svc->processTxQueue();          // Head/tail now at 200
    enqueue_seq(100);               // Wraps: segment 1 = 56 B, segment 2 = 44 B
    svc->processTxQueue();
    assert_wire_in_order(300);
}

void test_partial_first_segment_keeps_order_S4_003() {
    // S4-003: TX space runs out mid-segment-1, then the ISR frees space
    // before the segment-2 check. Writing segment 2 there put LATER bytes
    // on the wire ahead of segment 1's unsent tail, which consume() then
    // discarded. The fix writes segment 2 only after segment 1 completed.
    enqueue_seq(200);
    svc->processTxQueue();
    enqueue_seq(100);               // Wrapped: seg1 = 56 B, seg2 = 44 B

    // quick check, loop canWrite -> 5 B free (partial seg1 write: 5 of 56),
    // then plenty of space from the next query on (ISR drained the FIFO)
    uart->freeScript = {5, 5};
    uart->freeDefault = 4096;
    svc->processTxQueue();

    assert_wire_in_order(300);      // Gapless and in order, nothing discarded
    TEST_ASSERT_EQUAL(0, svc->getQueuedBytes());
}

void test_backpressure_leaves_rest_queued() {
    enqueue_seq(30);
    uart->freeScript = {10, 10};    // Quick check + loop: only 10 B fit
    uart->freeDefault = 0;          // Then the UART stays full
    svc->processTxQueue();
    assert_wire_in_order(10);
    TEST_ASSERT_EQUAL(20, svc->getQueuedBytes());

    uart->freeDefault = 4096;       // Space returns - the rest follows in order
    svc->processTxQueue();
    assert_wire_in_order(30);
}

void test_overflow_evicts_oldest() {
    // Ring holds 255 B: 200 queued + 100 more must evict the OLDEST 45
    enqueue_seq(200);
    enqueue_seq(100);
    TEST_ASSERT_EQUAL(45, svc->getDroppedBytes());
    svc->processTxQueue();
    // What remains is the newest tail of the sequence, still in order
    TEST_ASSERT_TRUE(uart->wire.size() > 0);
    for (size_t i = 1; i < uart->wire.size(); i++) {
        TEST_ASSERT_EQUAL_UINT8((uint8_t)(uart->wire[i - 1] + 1), uart->wire[i]);
    }
    TEST_ASSERT_EQUAL(255, uart->wire.size());
    TEST_ASSERT_EQUAL_UINT8(45, uart->wire.front());          // Oldest 45 (0..44) evicted
    TEST_ASSERT_EQUAL_UINT8((uint8_t)299, uart->wire.back()); // Newest byte survived
}

void test_enqueue_bounded_wait_drops_on_contention_S4_014() {
    // S4-014: enqueue must not block forever on the ring mutex
    test_sem_fail_takes(1);
    uint8_t b[4] = {1, 2, 3, 4};
    TEST_ASSERT_FALSE(svc->enqueue(b, 4));
    TEST_ASSERT_EQUAL(4, svc->getDroppedBytes());
    TEST_ASSERT_EQUAL(0, svc->getQueuedBytes());
}

void test_rx_only_roles_get_no_ring_S4_005() {
    // D1_SBUS_IN / D1_CRSF_IN install UART1 without a TX buffer: the service
    // must not allocate a ring that could never drain
    const uint8_t roles[] = {D1_SBUS_IN, D1_CRSF_IN};
    for (uint8_t role : roles) {
        config.device1.role = role;
        Uart1TxService rx_only;
        TEST_ASSERT_TRUE(rx_only.init(uart, 64));
        uint8_t b[3] = {9, 9, 9};
        TEST_ASSERT_FALSE(rx_only.enqueue(b, 3));   // No ring - refused
        TEST_ASSERT_EQUAL(0, rx_only.getQueuedBytes());
        rx_only.processTxQueue();                   // Must be a safe no-op
    }
    TEST_ASSERT_EQUAL(0, uart->wire.size());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_drains_in_order);
    RUN_TEST(test_wrapped_ring_drains_in_order);
    RUN_TEST(test_partial_first_segment_keeps_order_S4_003);
    RUN_TEST(test_backpressure_leaves_rest_queued);
    RUN_TEST(test_overflow_evicts_oldest);
    RUN_TEST(test_enqueue_bounded_wait_drops_on_contention_S4_014);
    RUN_TEST(test_rx_only_roles_get_no_ring_S4_005);
    return UNITY_END();
}
