// Native tests: UdpSender - datagram batching as it goes on the air.
// MAVLink/atomic batching (normal 2 / bulk 5 packets, MTU), RAW batching,
// and the SBUS fast path (3-frame batches, 50 ms stale discard) with and
// without the sender task driving processSendQueue() (batch timeouts).
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <vector>

#define private public
#define protected public
#include "protocols/packet_memory_pool.h"
#include "protocols/sbus_router.h"
#include "../../../src/protocols/sbus_router.cpp"
#include "protocols/udp_sender.h"
#undef private
#undef protected
#include "../../../src/protocols/rc_channels.cpp"

Config config;
DeviceStatistics g_deviceStats;
bool wifiIsReady() { return true; }

void test_logs_clear();

static AsyncUDP udp;
static UdpSender* sender = nullptr;

static ParsedPacket pkt(size_t size, bool keepWhole) {
    static uint8_t src[1500];
    for (size_t i = 0; i < size; i++) src[i] = (uint8_t)i;
    ParsedPacket p = {};
    p.data = src;
    p.size = size;
    p.allocSize = 0;
    p.hints.keepWhole = keepWhole;
    return p;
}

static void sbus_frame(uint8_t* f) {
    memset(f, 0, 25);
    f[0] = 0x0F;
}

void setUp() {
    test_set_millis(1000);
    test_logs_clear();
    g_udpDatagrams.clear();
    memset(&config.device4_config, 0, sizeof(config.device4_config));
    strcpy(config.device4_config.target_ip, "192.168.4.2");
    config.device4_config.port = 14550;
    sender = new UdpSender(&udp);
    sender->setBatchingEnabled(true);
}

void tearDown() {
    delete sender;
    sender = nullptr;
}

// --- MAVLink / atomic packets (queued, sender task path) ---

void test_atomic_normal_mode_two_per_datagram() {
    for (int i = 0; i < 4; i++) sender->enqueue(pkt(40, true));
    sender->processSendQueue(false);
    TEST_ASSERT_EQUAL(2, g_udpDatagrams.size());          // 2 + 2
    TEST_ASSERT_EQUAL(80, g_udpDatagrams[0].size());
}

void test_atomic_bulk_mode_five_per_datagram() {
    for (int i = 0; i < 10; i++) sender->enqueue(pkt(40, true));
    sender->processSendQueue(true);
    TEST_ASSERT_EQUAL(2, g_udpDatagrams.size());          // 5 + 5
    TEST_ASSERT_EQUAL(200, g_udpDatagrams[0].size());
}

void test_atomic_leftover_flushed_by_timeout() {
    for (int i = 0; i < 3; i++) sender->enqueue(pkt(40, true));
    sender->processSendQueue(false);
    TEST_ASSERT_EQUAL(1, g_udpDatagrams.size());          // 2 out, 1 waits
    test_advance_millis(6);                               // > 5 ms normal timeout
    sender->processSendQueue(false);
    TEST_ASSERT_EQUAL(2, g_udpDatagrams.size());
    TEST_ASSERT_EQUAL(40, g_udpDatagrams[1].size());
}

void test_atomic_never_exceeds_mtu() {
    for (int i = 0; i < 12; i++) sender->enqueue(pkt(280, true));  // MAVLink max-ish
    sender->processSendQueue(true);
    test_advance_millis(30);
    sender->processSendQueue(true);
    size_t total = 0;
    for (auto& d : g_udpDatagrams) {
        TEST_ASSERT_TRUE(d.size() <= UdpSender::MTU_SIZE);
        total += d.size();
    }
    TEST_ASSERT_EQUAL(12 * 280, total);                   // Nothing lost or duplicated
}

void test_raw_batching_by_timeout() {
    for (int i = 0; i < 3; i++) sender->enqueue(pkt(100, false));
    sender->processSendQueue(false);
    TEST_ASSERT_EQUAL(0, g_udpDatagrams.size());          // RAW waits for a gap
    test_advance_millis(6);
    sender->processSendQueue(false);
    TEST_ASSERT_EQUAL(1, g_udpDatagrams.size());
    TEST_ASSERT_EQUAL(300, g_udpDatagrams[0].size());
}

// --- SBUS fast path (sendDirect from SbusRouter) ---

// Feed SBUS frames at the router's native ~70 Hz for `ms` milliseconds;
// optionally run processSendQueue every 4 ms like the sender task does
static void run_sbus(uint32_t ms, bool senderTask) {
    uint8_t f[25];
    sbus_frame(f);
    for (uint32_t t = 0; t < ms; t++) {
        if (t % 14 == 0) sender->sendDirect(f, 25);
        if (senderTask && t % 4 == 0) sender->processSendQueue(false);
        test_advance_millis(1);
    }
}

static size_t sbus_frames_sent() {
    size_t frames = 0;
    for (auto& d : g_udpDatagrams) frames += d.size() / 25;
    return frames;
}

void test_sbus_native_rate_batches_of_three() {
    run_sbus(420, false);                                 // 30 frames, no sender task
    TEST_ASSERT_EQUAL(10, g_udpDatagrams.size());
    TEST_ASSERT_EQUAL(75, g_udpDatagrams[0].size());      // 3 frames per datagram
}

void test_sbus_70hz_batches_with_sender_task_S5_002() {
    // Robustness check: even if processSendQueue() ran on this sender, its
    // MAVLink batch timeout (5 ms) must not flush SBUS batches after every
    // frame. NOTE: the firmware's processSenders() skips D4_SBUS_UDP_TX, so
    // this path is NOT taken in the real pipeline (S5-002 was reclassified
    // as not reachable); the test guards the class's own consistency.
    sender->setSendRate(70);
    run_sbus(420, true);
    TEST_ASSERT_EQUAL(30, sbus_frames_sent());
    TEST_ASSERT_EQUAL(10, g_udpDatagrams.size());
    TEST_ASSERT_EQUAL(75, g_udpDatagrams[0].size());
}

// Frames that reach the air in 1 s at a limited rate must not depend on
// whether a sender task runs (it did: 0 without it - S5-001)
static void check_rate(uint8_t rate, size_t minFrames, size_t maxFrames) {
    for (int task = 0; task <= 1; task++) {
        delete sender;
        g_udpDatagrams.clear();
        sender = new UdpSender(&udp);
        sender->setSendRate(rate);
        run_sbus(1000, task != 0);
        char msg[64];
        snprintf(msg, sizeof(msg), "rate %u Hz, sender task %d", rate, task);
        size_t f = sbus_frames_sent();
        TEST_ASSERT_TRUE_MESSAGE(f >= minFrames && f <= maxFrames, msg);
        TEST_ASSERT_EQUAL_MESSAGE(f, g_udpDatagrams.size(), msg);   // One frame per datagram
    }
}

void test_sbus_rate_limited_sends_every_frame_S5_001() {
    // Router frames arrive every 14 ms; the scheduled limiter keeps the
    // configured average (50 Hz -> 5 of 7 frames, ~50/s; see test_rate_limit)
    check_rate(50, 47, 52);   // default rate
    check_rate(30, 28, 32);
    check_rate(20, 18, 21);
    check_rate(10, 9, 11);
}

void test_sbus_stale_measured_from_last_frame() {
    // A source gap > 50 ms discards the partial batch; frames arriving
    // steadily (14 ms apart) never count as stale even 28 ms after the first
    uint8_t f[25];
    sbus_frame(f);
    sender->sendDirect(f, 25);
    test_advance_millis(14);
    sender->sendDirect(f, 25);              // 2 frames pending
    test_advance_millis(60);                // Source gap
    sender->sendDirect(f, 25);              // Stale batch dropped, new batch of 1
    TEST_ASSERT_EQUAL(0, g_udpDatagrams.size());
    test_advance_millis(14);
    sender->sendDirect(f, 25);
    test_advance_millis(14);
    sender->sendDirect(f, 25);              // 3 fresh frames -> one datagram
    TEST_ASSERT_EQUAL(1, g_udpDatagrams.size());
    TEST_ASSERT_EQUAL(75, g_udpDatagrams[0].size());
}

// R2D2 text over UDP at a limited rate: one whole line per datagram, at the
// configured rate (consumers expect a limited rate - the radio's script floods)
void test_r2d2_text_rate_limited_one_line_per_datagram() {
    SbusRouter::getInstance()->allocateConvertBuffer();
    SbusRouter::getInstance()->setRcTextFormat(RC_TEXT_R2D2);
    sender->setSbusOutputFormat(SBUS_FMT_TEXT);
    sender->setSendRate(20);
    run_sbus(1000, false);
    SbusRouter::getInstance()->setRcTextFormat(RC_TEXT_ESP_BRIDGE);

    std::string line = "$";
    for (int i = 0; i < 16; i++) line += "-1024,";
    for (int i = 0; i < 8; i++) line += "0,";
    line += "\r\n";
    TEST_ASSERT_TRUE(g_udpDatagrams.size() >= 18 && g_udpDatagrams.size() <= 21);
    for (auto& d : g_udpDatagrams) {
        TEST_ASSERT_EQUAL_STRING(line.c_str(), std::string(d.begin(), d.end()).c_str());
    }
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_atomic_normal_mode_two_per_datagram);
    RUN_TEST(test_atomic_bulk_mode_five_per_datagram);
    RUN_TEST(test_atomic_leftover_flushed_by_timeout);
    RUN_TEST(test_atomic_never_exceeds_mtu);
    RUN_TEST(test_raw_batching_by_timeout);
    RUN_TEST(test_sbus_native_rate_batches_of_three);
    RUN_TEST(test_sbus_70hz_batches_with_sender_task_S5_002);
    RUN_TEST(test_sbus_rate_limited_sends_every_frame_S5_001);
    RUN_TEST(test_sbus_stale_measured_from_last_frame);
    RUN_TEST(test_r2d2_text_rate_limited_one_line_per_datagram);
    return UNITY_END();
}
