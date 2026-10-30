// Native tests: BluetoothBLESender queue path. A packet longer than one
// notification may go out partially when the NimBLE mbuf pool runs dry;
// the remainder must follow on a later pass, never be dropped or resent
// from the start (audit finding S5-021).
#define BLE_ENABLED
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <vector>

#include "protocols/packet_memory_pool.h"
#include "protocols/sbus_router.h"
#include "../../../src/protocols/sbus_router.cpp"
#include "protocols/bluetooth_ble_sender.h"
#include "../../../src/protocols/rc_channels.cpp"

Config config;
DeviceStatistics g_deviceStats;
bool wifiIsReady() { return true; }

void test_logs_clear();

// Fake NimBLE link: every notify carries up to BLE_TX_MTU_SIZE bytes and is
// recorded; g_notifyBudget limits how many notifies succeed (mbuf pool)
static std::vector<uint8_t> g_air;
static int g_notifyBudget = 1000;

BluetoothBLE::BluetoothBLE() { connected = true; initialized = true; txAttrHandle = 1; }
BluetoothBLE::~BluetoothBLE() {}

size_t BluetoothBLE::write(const uint8_t* data, size_t len) {
    size_t totalSent = 0;
    while (totalSent < len) {
        if (g_notifyBudget <= 0) break;
        g_notifyBudget--;
        size_t chunk = std::min(len - totalSent, (size_t)BLE_TX_MTU_SIZE);
        g_air.insert(g_air.end(), data + totalSent, data + totalSent + chunk);
        totalSent += chunk;
    }
    return totalSent;
}

BluetoothBLE* bluetoothBLE = nullptr;
static BluetoothBLESender* sender = nullptr;

static uint8_t g_src[512];

static ParsedPacket pkt(size_t size) {
    ParsedPacket p = {};
    p.data = g_src;
    p.size = size;
    p.allocSize = 0;
    return p;
}

void setUp() {
    test_set_millis(1000);
    test_logs_clear();
    for (size_t i = 0; i < sizeof(g_src); i++) g_src[i] = (uint8_t)(i * 7 + 1);
    g_air.clear();
    g_notifyBudget = 1000;
    bluetoothBLE = new BluetoothBLE();
    sender = new BluetoothBLESender();
}

void tearDown() {
    delete sender;
    delete bluetoothBLE;
    sender = nullptr;
    bluetoothBLE = nullptr;
}

// Run send passes, stepping past the sender's backoff (max 5 ms) each time
static void pump(int passes) {
    for (int i = 0; i < passes; i++) {
        sender->processSendQueue(false);
        test_advance_millis(6);
    }
}

void test_whole_packet_in_one_pass() {
    TEST_ASSERT_TRUE(sender->enqueue(pkt(280)));          // MAVLink v2 max: 2 notifies
    pump(1);
    TEST_ASSERT_EQUAL(280, g_air.size());
    TEST_ASSERT_EQUAL_MEMORY(g_src, g_air.data(), 280);
    TEST_ASSERT_EQUAL(0, sender->getQueueDepth());
}

void test_partial_write_continues_from_offset_S5_021() {
    TEST_ASSERT_TRUE(sender->enqueue(pkt(280)));
    g_notifyBudget = 1;                                   // 2nd notify fails
    pump(1);
    TEST_ASSERT_EQUAL(BLE_TX_MTU_SIZE, g_air.size());
    TEST_ASSERT_EQUAL(1, sender->getQueueDepth());         // Remainder still queued

    g_notifyBudget = 1000;
    pump(1);
    TEST_ASSERT_EQUAL(280, g_air.size());                 // No loss, no duplicate
    TEST_ASSERT_EQUAL_MEMORY(g_src, g_air.data(), 280);
    TEST_ASSERT_EQUAL(0, sender->getQueueDepth());
}

void test_raw_chunk_resumes_across_several_failures_S5_021() {
    // RAW chunks reach 512 bytes = 3 notifies; one notify per pass
    TEST_ASSERT_TRUE(sender->enqueue(pkt(512)));
    TEST_ASSERT_TRUE(sender->enqueue(pkt(40)));
    for (int i = 0; i < 4; i++) {
        g_notifyBudget = 1;
        pump(1);
    }
    TEST_ASSERT_EQUAL(512 + 40, g_air.size());
    TEST_ASSERT_EQUAL_MEMORY(g_src, g_air.data(), 512);
    TEST_ASSERT_EQUAL_MEMORY(g_src, g_air.data() + 512, 40);
    TEST_ASSERT_EQUAL(0, sender->getQueueDepth());
}

void test_nothing_sent_keeps_packet() {
    TEST_ASSERT_TRUE(sender->enqueue(pkt(100)));
    g_notifyBudget = 0;
    pump(3);
    TEST_ASSERT_EQUAL(0, g_air.size());
    TEST_ASSERT_EQUAL(1, sender->getQueueDepth());
    g_notifyBudget = 1000;
    pump(1);
    TEST_ASSERT_EQUAL(100, g_air.size());
    TEST_ASSERT_EQUAL(0, sender->getQueueDepth());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_whole_packet_in_one_pass);
    RUN_TEST(test_partial_write_continues_from_offset_S5_021);
    RUN_TEST(test_raw_chunk_resumes_across_several_failures_S5_021);
    RUN_TEST(test_nothing_sent_keeps_packet);
    return UNITY_END();
}
