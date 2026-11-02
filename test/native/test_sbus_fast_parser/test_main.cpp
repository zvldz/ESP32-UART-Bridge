// Native tests: SbusFastParser framing on raw byte streams - resync on
// garbage, invalid end byte, frames straddling the ring wrap, partial frames,
// all four valid end bytes, and channel unpacking (11-bit) into microseconds.
#include "../stubs/stubs.cpp"

#include <unity.h>

#define private public
#define protected public
#include "protocols/packet_memory_pool.h"
#include "protocols/packet_sender.h"
#include "protocols/sbus_router.h"
#include "../../../src/protocols/sbus_router.cpp"
#undef private
#undef protected
#include "protocols/sbus_fast_parser.h"
#include "../../../src/protocols/rc_channels.cpp"

Config config;
DeviceStatistics g_deviceStats;

void test_logs_clear();

class CaptureSender : public PacketSender {
public:
    int frames = 0;
    uint8_t last[25] = {0};
    size_t sendDirect(const uint8_t* d, size_t n) override {
        if (n == 25) { memcpy(last, d, 25); frames++; }
        return n;
    }
    void processSendQueue(bool) override {}
    bool isReady() const override { return true; }
    const char* getName() const override { return "Capture"; }
};

static CaptureSender* out = nullptr;
static CircularBuffer* buf = nullptr;
static SbusFastParser* parser = nullptr;

// Pack 16 x 11-bit channels little-endian, the inverse of unpackSbusChannels
static void pack_channels(const uint16_t* ch, uint8_t* data22) {
    memset(data22, 0, 22);
    for (int i = 0; i < 16; i++) {
        uint32_t bit = (uint32_t)i * 11;
        for (int b = 0; b < 11; b++) {
            if (ch[i] & (1u << b)) {
                uint32_t pos = bit + b;
                data22[pos / 8] |= (uint8_t)(1u << (pos % 8));
            }
        }
    }
}

static void make_frame(uint8_t* f, uint16_t fill, uint8_t endByte = 0x00) {
    uint16_t ch[16];
    for (int i = 0; i < 16; i++) ch[i] = fill;
    f[0] = 0x0F;
    pack_channels(ch, f + 1);
    f[23] = 0x00;     // flags
    f[24] = endByte;
}

static void feed(const uint8_t* d, size_t n) { TEST_ASSERT_EQUAL(n, buf->write(d, n)); }

// Run the parser the way the pipeline does: until it reports no progress
static void drain() {
    for (int guard = 0; guard < 1000; guard++) {
        if (!parser->tryFastProcess(buf, nullptr)) break;
    }
}

void setUp() {
    test_set_millis(5000);
    test_logs_clear();
    delete SbusRouter::instance;
    SbusRouter::instance = nullptr;
    out = new CaptureSender();
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_DEVICE1, 0);
    r->registerOutput(out);
    buf = new CircularBuffer();
    buf->init(256);
    parser = new SbusFastParser(SBUS_SOURCE_DEVICE1);
}

void tearDown() {
    delete parser;
    delete buf;
    delete SbusRouter::instance;
    SbusRouter::instance = nullptr;
    delete out;
}

void test_channel_pack_unpack_roundtrip() {
    uint16_t in[16], outCh[16];
    for (int i = 0; i < 16; i++) in[i] = (uint16_t)((i * 131 + 7) & 0x7FF);
    uint8_t data[22];
    pack_channels(in, data);
    unpackSbusChannels(data, outCh);
    TEST_ASSERT_EQUAL_UINT16_ARRAY(in, outCh, 16);
}

void test_valid_frame_routed_and_channels_converted() {
    uint8_t f[25];
    make_frame(f, 992);  // SBUS center
    feed(f, 25);
    drain();
    TEST_ASSERT_EQUAL(1, out->frames);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, out->last, 25);
    TEST_ASSERT_EQUAL(1, parser->getValidFrames());
    TEST_ASSERT_EQUAL(0, buf->available());
    // OpenTX/EdgeTX-compatible mapping: 992 -> 1500 us, endpoints 172/1811 -> 988/2012
    TEST_ASSERT_EQUAL_UINT16(1500, rcChannels.channels[0]);
    TEST_ASSERT_EQUAL_UINT16(988, sbusToUs(172));
    TEST_ASSERT_EQUAL_UINT16(2012, sbusToUs(1811));
}

void test_monitor_shows_only_the_routed_source_S6_017() {
    // Two live sources: D1 is active, D3 is a backup. The web RC monitor must
    // follow the frames that go out, not whichever source parsed last
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_DEVICE3, 2);
    CircularBuffer buf3;
    buf3.init(256);
    SbusFastParser parser3(SBUS_SOURCE_DEVICE3);

    uint8_t f1[25], f3[25];
    make_frame(f1, 992);    // 1500 us
    make_frame(f3, 1811);   // 2012 us
    for (int i = 0; i < 3; i++) {
        feed(f1, 25);
        drain();
        TEST_ASSERT_EQUAL(25, buf3.write(f3, 25));
        parser3.tryFastProcess(&buf3, nullptr);
        TEST_ASSERT_EQUAL_UINT16(1500, rcChannels.channels[0]);
        test_advance_millis(14);
    }
    TEST_ASSERT_EQUAL(SBUS_SOURCE_DEVICE1, r->getActiveSource());
}

void test_resync_after_leading_garbage() {
    const uint8_t junk[] = {0x55, 0xAA, 0x01, 0x02, 0x0F, 0x33, 0x99};  // incl. a false 0x0F
    uint8_t f[25];
    make_frame(f, 1000);
    feed(junk, sizeof(junk));
    feed(f, 25);
    drain();
    TEST_ASSERT_EQUAL(1, out->frames);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, out->last, 25);
}

void test_invalid_end_byte_rejected_then_recovers() {
    uint8_t bad[25], good[25];
    make_frame(bad, 1200, 0x55);   // Invalid end byte
    make_frame(good, 1300);
    feed(bad, 25);
    feed(good, 25);
    drain();
    TEST_ASSERT_TRUE(parser->getInvalidFrames() >= 1);
    TEST_ASSERT_EQUAL(1, out->frames);               // Only the good one went out
    TEST_ASSERT_EQUAL_UINT8_ARRAY(good, out->last, 25);
}

void test_all_valid_end_bytes_accepted() {
    const uint8_t ends[] = {0x00, 0x04, 0x14, 0x24, 0x34};
    for (uint8_t e : ends) {
        uint8_t f[25];
        make_frame(f, 500, e);
        feed(f, 25);
    }
    drain();
    TEST_ASSERT_EQUAL(5, out->frames);
    TEST_ASSERT_EQUAL(0, parser->getInvalidFrames());
}

void test_partial_frame_waits_for_rest() {
    uint8_t f[25];
    make_frame(f, 700);
    feed(f, 10);
    TEST_ASSERT_FALSE(parser->tryFastProcess(buf, nullptr));
    TEST_ASSERT_EQUAL(10, buf->available());   // Nothing consumed while waiting
    feed(f + 10, 15);
    drain();
    TEST_ASSERT_EQUAL(1, out->frames);
}

void test_frame_straddling_ring_wrap() {
    // Advance the ring so the next frame crosses the end of the buffer
    uint8_t filler[240];
    memset(filler, 0x77, sizeof(filler));   // Non-0x0F junk: consumed by resync
    feed(filler, sizeof(filler));
    drain();
    // The parser acts only with a full frame's worth (25 B) buffered, so the
    // last 24 junk bytes wait for more data - that is the expected contract
    TEST_ASSERT_EQUAL(24, buf->available());

    uint8_t f[25];
    make_frame(f, 1811);
    feed(f, 25);                             // Ring bytes 240..255 + 0..8: crosses the wrap
    drain();
    TEST_ASSERT_EQUAL(1, out->frames);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, out->last, 25);
}

void test_back_to_back_stream() {
    uint8_t f[25];
    int sent = 0;
    for (int i = 0; i < 9; i++) {           // 225 bytes, fits the 255-byte ring
        make_frame(f, (uint16_t)(200 + i * 100));
        feed(f, 25);
        sent++;
    }
    drain();
    TEST_ASSERT_EQUAL(sent, out->frames);
    TEST_ASSERT_EQUAL(0, buf->available());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_channel_pack_unpack_roundtrip);
    RUN_TEST(test_valid_frame_routed_and_channels_converted);
    RUN_TEST(test_resync_after_leading_garbage);
    RUN_TEST(test_invalid_end_byte_rejected_then_recovers);
    RUN_TEST(test_all_valid_end_bytes_accepted);
    RUN_TEST(test_monitor_shows_only_the_routed_source_S6_017);
    RUN_TEST(test_partial_frame_waits_for_rest);
    RUN_TEST(test_frame_straddling_ring_wrap);
    RUN_TEST(test_back_to_back_stream);
    return UNITY_END();
}
