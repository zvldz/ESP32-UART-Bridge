// Native tests: UsbSender::sendDirect, the fast path the SBUS router and the
// CRSF parser call from the bridge task. A frame that does not fit the USB
// TX buffer whole must be skipped (and counted), never written - writing
// would block the bridge task on a host that stopped reading and could tear
// the frame (audit finding S5-025).
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <vector>
#include <string>

#include "protocols/packet_memory_pool.h"
#include "protocols/sbus_router.h"
#include "../../../src/protocols/sbus_router.cpp"
#include "protocols/usb_sender.h"
#include "../../../src/protocols/rc_channels.cpp"

Config config;
DeviceStatistics g_deviceStats;
bool wifiIsReady() { return true; }

void test_logs_clear();

// Fake USB port: fixed free space, records every write() call
class FakeUsb : public UsbInterface {
public:
    int freeSpace = 2048;
    int writeCalls = 0;
    std::vector<uint8_t> out;

    void init() override {}
    int available() override { return 0; }
    int availableForWrite() override { return freeSpace; }
    int read() override { return -1; }
    size_t write(uint8_t data) override { return write(&data, 1); }
    size_t write(const uint8_t* buffer, size_t size) override {
        writeCalls++;
        out.insert(out.end(), buffer, buffer + size);
        return size;
    }
    bool connected() override { return true; }
    void flush() override {}
    void end() override {}
};

static FakeUsb* usb = nullptr;
static UsbSender* sender = nullptr;

static void sbus_frame(uint8_t* f) {
    memset(f, 0, 25);
    f[0] = 0x0F;
}

void setUp() {
    test_set_millis(1000);
    test_logs_clear();
    usb = new FakeUsb();
    sender = new UsbSender(usb);
}

void tearDown() {
    SbusRouter::getInstance()->setRcTextFormat(RC_TEXT_ESP_BRIDGE);
    delete sender;
    delete usb;
    sender = nullptr;
    usb = nullptr;
}

void test_frame_fits_is_written() {
    uint8_t f[25];
    sbus_frame(f);
    TEST_ASSERT_EQUAL(25, sender->sendDirect(f, 25));
    TEST_ASSERT_EQUAL(1, usb->writeCalls);
    TEST_ASSERT_EQUAL(0, sender->getDroppedCount());
}

void test_binary_frame_not_fitting_is_skipped_S5_025() {
    uint8_t f[25];
    sbus_frame(f);
    usb->freeSpace = 24;                                  // One byte short
    TEST_ASSERT_EQUAL(0, sender->sendDirect(f, 25));
    TEST_ASSERT_EQUAL(0, usb->writeCalls);                // No blocking write
    TEST_ASSERT_EQUAL(1, sender->getDroppedCount());

    usb->freeSpace = 25;                                  // Exactly fits
    TEST_ASSERT_EQUAL(25, sender->sendDirect(f, 25));
    TEST_ASSERT_EQUAL(1, usb->writeCalls);
}

void test_text_line_checked_after_conversion_S5_025() {
    // The check must use the converted text length, not the 25-byte frame
    SbusRouter::getInstance()->allocateConvertBuffer();
    sender->setSbusOutputFormat(SBUS_FMT_TEXT);
    uint8_t f[25];
    sbus_frame(f);
    usb->freeSpace = 40;                                  // Fits 25 B, not the "RC ..." line
    TEST_ASSERT_EQUAL(0, sender->sendDirect(f, 25));
    TEST_ASSERT_EQUAL(0, usb->writeCalls);
    TEST_ASSERT_EQUAL(1, sender->getDroppedCount());

    usb->freeSpace = 2048;
    size_t n = sender->sendDirect(f, 25);
    TEST_ASSERT_TRUE(n > 40);
    TEST_ASSERT_EQUAL('R', usb->out[0]);
    TEST_ASSERT_EQUAL('\n', usb->out[n - 1]);             // Whole line
}

void test_crsf_raw_frame_not_fitting_is_skipped_S5_025() {
    uint8_t crsf[26] = {0xC8, 24, 0x16};                  // RC channels frame size
    usb->freeSpace = 10;
    TEST_ASSERT_EQUAL(0, sender->sendDirect(crsf, sizeof(crsf)));
    TEST_ASSERT_EQUAL(0, usb->writeCalls);
    usb->freeSpace = 64;
    TEST_ASSERT_EQUAL(26, sender->sendDirect(crsf, sizeof(crsf)));
    TEST_ASSERT_EQUAL(1, sender->getDroppedCount());
}

// R2D2 text lines (router format) leave at the output's rate, whole
void test_r2d2_text_lines_rate_limited() {
    SbusRouter::getInstance()->allocateConvertBuffer();
    SbusRouter::getInstance()->setRcTextFormat(RC_TEXT_R2D2);
    sender->setSbusOutputFormat(SBUS_FMT_TEXT);
    sender->setSendRate(10);                              // 10 Hz = 100 ms
    uint8_t f[25];
    sbus_frame(f);                                        // All channels 0 -> 988 us -> -1024
    for (int i = 0; i < 70; i++) {                        // 1 s of frames at ~70 Hz
        sender->sendDirect(f, 25);
        test_advance_millis(14);
    }
    std::string out(usb->out.begin(), usb->out.end());
    std::string line = "$";
    for (int i = 0; i < 16; i++) line += "-1024,";
    for (int i = 0; i < 8; i++) line += "0,";
    line += "\r\n";
    TEST_ASSERT_EQUAL(10, usb->writeCalls);               // 980 ms at 10 Hz
    TEST_ASSERT_EQUAL(10 * line.size(), out.size());
    TEST_ASSERT_EQUAL_STRING(line.c_str(), out.substr(0, line.size()).c_str());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_frame_fits_is_written);
    RUN_TEST(test_binary_frame_not_fitting_is_skipped_S5_025);
    RUN_TEST(test_text_line_checked_after_conversion_S5_025);
    RUN_TEST(test_crsf_raw_frame_not_fitting_is_skipped_S5_025);
    RUN_TEST(test_r2d2_text_lines_rate_limited);
    return UNITY_END();
}
