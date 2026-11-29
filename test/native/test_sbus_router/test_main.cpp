// Native tests: SbusRouter FSM on a mocked clock - source registration
// gate (the S4-006/007/009 reject behavior), single-source passthrough,
// auto failover + anti-flap, OK/HOLD/FAILSAFE transitions, timing keeper
// (incl. a characterization test for the open R3 question).
#include "../stubs/stubs.cpp"

#include <unity.h>

// Test-only access to the singleton's internals (reset between tests)
#define private public
#define protected public
#include "protocols/packet_memory_pool.h"
#include "protocols/packet_sender.h"
#include "protocols/sbus_router.h"
#include "../../../src/protocols/sbus_router.cpp"
#undef private
#undef protected

void test_logs_clear();

// Output sender that records every frame it was handed
class CaptureSender : public PacketSender {
public:
    int framesSent = 0;
    uint8_t lastFrame[25] = {0};

    size_t sendDirect(const uint8_t* data, size_t size) override {
        if (size == 25) {
            memcpy(lastFrame, data, 25);
            framesSent++;
        }
        return size;
    }
    void processSendQueue(bool) override {}
    bool isReady() const override { return true; }
    const char* getName() const override { return "Capture"; }
};

static CaptureSender* out = nullptr;

static void make_frame(uint8_t* f, uint8_t marker = 0, uint8_t flags = 0) {
    memset(f, 0, 25);
    f[0] = 0x0F;      // SBUS start byte
    f[1] = marker;    // Distinguish frames in assertions
    f[23] = flags;    // Failsafe/frame-lost bits
    f[24] = 0x00;     // SBUS end byte
}

void setUp() {
    test_set_millis(10000);
    test_logs_clear();
    // Fresh router per test
    delete SbusRouter::instance;
    SbusRouter::instance = nullptr;
    out = new CaptureSender();
    SbusRouter::getInstance()->registerOutput(out);
}

void tearDown() {
    delete SbusRouter::instance;
    SbusRouter::instance = nullptr;
    delete out;
    out = nullptr;
}

void test_unregistered_source_is_rejected() {
    // Root cause behind S4-006/S4-007: frames from a source nobody
    // registered must be refused, not routed
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_DEVICE1, 0);

    uint8_t f[25];
    make_frame(f, 1);
    TEST_ASSERT_FALSE(r->routeFrame(f, SBUS_SOURCE_DEVICE2));
    TEST_ASSERT_EQUAL(0, out->framesSent);
    TEST_ASSERT_TRUE(r->routeFrame(f, SBUS_SOURCE_DEVICE1));
    TEST_ASSERT_EQUAL(1, out->framesSent);
}

void test_invalid_frames_rejected() {
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_DEVICE1, 0);

    uint8_t f[25];
    make_frame(f, 1);
    f[0] = 0x0E;  // Wrong start byte
    TEST_ASSERT_FALSE(r->routeFrame(f, SBUS_SOURCE_DEVICE1));
    TEST_ASSERT_FALSE(r->routeFrame(nullptr, SBUS_SOURCE_DEVICE1));
    TEST_ASSERT_FALSE(r->routeFrame(f, 7));  // Bad source id
    TEST_ASSERT_EQUAL(0, out->framesSent);
}

void test_single_source_passes_failsafe_bits_through() {
    // Transport contract: with ONE configured source the router passes
    // everything through, including failsafe bits, and skips failover logic
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_UDP, 3);

    uint8_t f[25];
    make_frame(f, 7, 0x0C);  // Failsafe + frame lost set by the source
    TEST_ASSERT_TRUE(r->routeFrame(f, SBUS_SOURCE_UDP));
    TEST_ASSERT_EQUAL(1, out->framesSent);
    TEST_ASSERT_EQUAL_HEX8(0x0C, out->lastFrame[23]);  // Bits untouched
    TEST_ASSERT_EQUAL(SbusRouter::State::OK, r->getState());
}

void test_auto_failover_to_fresh_source() {
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_DEVICE1, 0);
    r->registerSource(SBUS_SOURCE_UDP, 3);

    uint8_t f[25];
    make_frame(f, 1);
    TEST_ASSERT_TRUE(r->routeFrame(f, SBUS_SOURCE_DEVICE1));
    TEST_ASSERT_EQUAL(SBUS_SOURCE_DEVICE1, r->getActiveSource());

    // Device1 goes silent; UDP keeps sending
    test_advance_millis(150);
    make_frame(f, 2);
    TEST_ASSERT_TRUE(r->routeFrame(f, SBUS_SOURCE_UDP));
    TEST_ASSERT_EQUAL(SBUS_SOURCE_UDP, r->getActiveSource());
    TEST_ASSERT_EQUAL(2, out->lastFrame[1]);  // UDP frame went out
}

void test_anti_flap_blocks_immediate_return() {
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_DEVICE1, 0);
    r->registerSource(SBUS_SOURCE_UDP, 3);

    uint8_t f[25];
    make_frame(f, 1);
    r->routeFrame(f, SBUS_SOURCE_DEVICE1);
    test_advance_millis(150);
    make_frame(f, 2);
    r->routeFrame(f, SBUS_SOURCE_UDP);
    TEST_ASSERT_EQUAL(SBUS_SOURCE_UDP, r->getActiveSource());

    // Device1 comes right back: higher priority, but the switch away from
    // it was < switchDelayMs ago - anti-flap must hold the line on UDP
    test_advance_millis(10);
    make_frame(f, 3);
    TEST_ASSERT_FALSE(r->routeFrame(f, SBUS_SOURCE_DEVICE1));
    TEST_ASSERT_EQUAL(SBUS_SOURCE_UDP, r->getActiveSource());

    // After the anti-flap window Device1 wins again by priority
    test_advance_millis(600);
    make_frame(f, 4);
    TEST_ASSERT_TRUE(r->routeFrame(f, SBUS_SOURCE_DEVICE1));
    TEST_ASSERT_EQUAL(SBUS_SOURCE_DEVICE1, r->getActiveSource());
}

void test_failsafe_source_yields_to_healthy_backup_S6_005() {
    // A receiver that lost its radio link keeps streaming FRESH frames with
    // the failsafe bit; freshness alone must not keep it active
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_DEVICE1, 0);
    r->registerSource(SBUS_SOURCE_UDP, 3);

    uint8_t f[25];
    make_frame(f, 1);
    r->routeFrame(f, SBUS_SOURCE_DEVICE1);
    make_frame(f, 2);
    r->routeFrame(f, SBUS_SOURCE_UDP);
    TEST_ASSERT_EQUAL(SBUS_SOURCE_DEVICE1, r->getActiveSource());

    // D1 starts reporting failsafe but keeps streaming every 14 ms; UDP stays healthy
    for (int i = 0; i < 10; i++) {
        test_advance_millis(14);
        make_frame(f, 3, 0x08);
        r->routeFrame(f, SBUS_SOURCE_DEVICE1);
        make_frame(f, 4);
        r->routeFrame(f, SBUS_SOURCE_UDP);
        TEST_ASSERT_EQUAL(SBUS_SOURCE_UDP, r->getActiveSource());
    }
    TEST_ASSERT_EQUAL(4, out->lastFrame[1]);       // The healthy UDP frame went out
    TEST_ASSERT_EQUAL(0, out->lastFrame[23]);      // ... without failsafe bits

    // D1 clears the flag: higher priority wins again, but only after the
    // anti-flap window of the earlier switch
    make_frame(f, 5);
    TEST_ASSERT_FALSE(r->routeFrame(f, SBUS_SOURCE_DEVICE1));
    TEST_ASSERT_EQUAL(SBUS_SOURCE_UDP, r->getActiveSource());
    test_advance_millis(600);
    make_frame(f, 6);
    r->routeFrame(f, SBUS_SOURCE_UDP);             // UDP stays fresh
    make_frame(f, 7);
    TEST_ASSERT_TRUE(r->routeFrame(f, SBUS_SOURCE_DEVICE1));
    TEST_ASSERT_EQUAL(SBUS_SOURCE_DEVICE1, r->getActiveSource());
}

void test_all_sources_failsafe_keeps_priority_order_S6_005() {
    // Nothing healthy: the output keeps receiving frames (with the failsafe
    // bit, so the flight controller reacts) from the highest-priority source
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_DEVICE1, 0);
    r->registerSource(SBUS_SOURCE_UDP, 3);

    uint8_t f[25];
    make_frame(f, 1, 0x08);
    TEST_ASSERT_TRUE(r->routeFrame(f, SBUS_SOURCE_DEVICE1));
    make_frame(f, 2, 0x08);
    TEST_ASSERT_FALSE(r->routeFrame(f, SBUS_SOURCE_UDP));
    TEST_ASSERT_EQUAL(SBUS_SOURCE_DEVICE1, r->getActiveSource());

    test_advance_millis(14);
    make_frame(f, 3, 0x08);
    TEST_ASSERT_TRUE(r->routeFrame(f, SBUS_SOURCE_DEVICE1));
    TEST_ASSERT_EQUAL(3, out->lastFrame[1]);
    TEST_ASSERT_EQUAL(0x08, out->lastFrame[23]);
}

void test_failsafe_source_stays_without_alternative_S6_005() {
    // The only live source reports failsafe and the backup is silent: no switch
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_DEVICE1, 0);
    r->registerSource(SBUS_SOURCE_UDP, 3);

    uint8_t f[25];
    for (int i = 0; i < 5; i++) {
        make_frame(f, 1, 0x08);
        TEST_ASSERT_TRUE(r->routeFrame(f, SBUS_SOURCE_DEVICE1));
        test_advance_millis(14);
    }
    TEST_ASSERT_EQUAL(SBUS_SOURCE_DEVICE1, r->getActiveSource());
}

void test_flag_byte_layout_S6_014() {
    // SBUS byte 23: bit0 CH17, bit1 CH18, bit2 frame lost, bit3 failsafe
    SbusFlags f = extractSbusFlags(0x01);
    TEST_ASSERT_TRUE(f.ch17);
    TEST_ASSERT_FALSE(f.ch18 || f.frameLost || f.failsafe);
    f = extractSbusFlags(0x02);
    TEST_ASSERT_TRUE(f.ch18);
    TEST_ASSERT_FALSE(f.ch17 || f.frameLost || f.failsafe);
    f = extractSbusFlags(0x04);
    TEST_ASSERT_TRUE(f.frameLost);
    TEST_ASSERT_FALSE(f.ch17 || f.ch18 || f.failsafe);
    f = extractSbusFlags(0x08);
    TEST_ASSERT_TRUE(f.failsafe);
    TEST_ASSERT_FALSE(f.ch17 || f.ch18 || f.frameLost);
}

void test_failsafe_state_machine() {
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_DEVICE1, 0);
    r->registerSource(SBUS_SOURCE_DEVICE2, 1);
    r->setManualSource(SBUS_SOURCE_DEVICE1);  // Pin active source

    uint8_t f[25];
    make_frame(f, 1);
    r->routeFrame(f, SBUS_SOURCE_DEVICE1);
    TEST_ASSERT_EQUAL(SbusRouter::State::OK, r->getState());

    // Active source silent for 60 ms: OK -> HOLD (D2 traffic drives the FSM)
    test_advance_millis(60);
    make_frame(f, 2);
    r->routeFrame(f, SBUS_SOURCE_DEVICE2);
    TEST_ASSERT_EQUAL(SbusRouter::State::HOLD, r->getState());

    // Silent past 100 ms: HOLD -> FAILSAFE
    test_advance_millis(90);
    r->routeFrame(f, SBUS_SOURCE_DEVICE2);
    TEST_ASSERT_EQUAL(SbusRouter::State::FAILSAFE, r->getState());

    // Recovery requires TWO fresh frames from the active source
    make_frame(f, 3);
    r->routeFrame(f, SBUS_SOURCE_DEVICE1);
    TEST_ASSERT_EQUAL(SbusRouter::State::FAILSAFE, r->getState());
    test_advance_millis(10);
    r->routeFrame(f, SBUS_SOURCE_DEVICE1);
    TEST_ASSERT_EQUAL(SbusRouter::State::OK, r->getState());
}

void test_state_advances_on_tick_while_source_silent_S6_015() {
    // Single source goes silent: no frame arrives to drive the FSM, tick() must
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_DEVICE1, 0);

    uint8_t f[25];
    make_frame(f, 1);
    r->routeFrame(f, SBUS_SOURCE_DEVICE1);
    TEST_ASSERT_EQUAL(SbusRouter::State::OK, r->getState());

    test_advance_millis(60);
    r->tick();
    TEST_ASSERT_EQUAL(SbusRouter::State::HOLD, r->getState());
    test_advance_millis(60);
    r->tick();
    TEST_ASSERT_EQUAL(SbusRouter::State::FAILSAFE, r->getState());

    // One fresh frame is not enough to leave FAILSAFE, tick() must not count
    // recovery on its own; the second real frame recovers
    make_frame(f, 2);
    r->routeFrame(f, SBUS_SOURCE_DEVICE1);
    r->tick();
    r->tick();
    TEST_ASSERT_EQUAL(SbusRouter::State::FAILSAFE, r->getState());
    test_advance_millis(10);
    r->routeFrame(f, SBUS_SOURCE_DEVICE1);
    TEST_ASSERT_EQUAL(SbusRouter::State::OK, r->getState());
}

void test_tick_before_any_frame_keeps_state_ok_S6_015() {
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_DEVICE1, 0);
    test_advance_millis(5000);
    r->tick();
    TEST_ASSERT_EQUAL(SbusRouter::State::OK, r->getState());
}

void test_timing_keeper_repeats_carry_failsafe_after_100ms_S6_015() {
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_UDP, 3);
    r->setTimingKeeper(true);
    r->setUdpSourceTimeout(1000);

    uint8_t f[25];
    make_frame(f, 9);
    r->routeFrame(f, SBUS_SOURCE_UDP);

    // Short lag: repeats are clean
    test_advance_millis(60);
    r->tick();
    TEST_ASSERT_EQUAL_HEX8(0x00, out->lastFrame[23]);

    // Silence beyond 100 ms: repeats tell the FC about failsafe
    test_advance_millis(60);
    r->tick();
    TEST_ASSERT_EQUAL(SbusRouter::State::FAILSAFE, r->getState());
    TEST_ASSERT_EQUAL_HEX8(0x0C, out->lastFrame[23]);
}

void test_single_frame_in_failsafe_keeps_repeats_flagged_F_002() {
    // Flapping WiFi: one UDP frame during FAILSAFE does not recover the router,
    // so the repeats that follow must still carry the failsafe bits
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_UDP, 3);
    r->setTimingKeeper(true);
    r->setUdpSourceTimeout(1000);

    uint8_t f[25];
    make_frame(f, 9);
    r->routeFrame(f, SBUS_SOURCE_UDP);
    test_advance_millis(60);
    r->tick();
    test_advance_millis(60);
    r->tick();
    TEST_ASSERT_EQUAL(SbusRouter::State::FAILSAFE, r->getState());

    make_frame(f, 10);                 // One clean frame arrives...
    r->routeFrame(f, SBUS_SOURCE_UDP);
    TEST_ASSERT_EQUAL(SbusRouter::State::FAILSAFE, r->getState());

    test_advance_millis(25);           // ...then the link drops again
    r->tick();
    TEST_ASSERT_EQUAL(10, out->lastFrame[1]);           // Repeat of the latest frame
    TEST_ASSERT_EQUAL_HEX8(0x0C, out->lastFrame[23]);   // still flagged

    // Two real frames recover; repeats are clean again
    test_advance_millis(5);
    r->routeFrame(f, SBUS_SOURCE_UDP);
    TEST_ASSERT_EQUAL(SbusRouter::State::OK, r->getState());
    test_advance_millis(25);
    r->tick();
    TEST_ASSERT_EQUAL_HEX8(0x00, out->lastFrame[23]);
}

void test_backup_frames_do_not_count_towards_recovery_F_005() {
    // Manual mode keeps D1 active while UDP keeps streaming: after FAILSAFE one
    // D1 frame plus a UDP frame must not count as the two recovery frames
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_DEVICE1, 0);
    r->registerSource(SBUS_SOURCE_UDP, 3);
    r->setManualSource(SBUS_SOURCE_DEVICE1);

    uint8_t f[25];
    make_frame(f, 1);
    r->routeFrame(f, SBUS_SOURCE_DEVICE1);
    test_advance_millis(60);
    r->tick();
    test_advance_millis(60);
    r->tick();
    TEST_ASSERT_EQUAL(SbusRouter::State::FAILSAFE, r->getState());

    r->routeFrame(f, SBUS_SOURCE_DEVICE1);     // 1st real frame of the active source
    test_advance_millis(7);
    make_frame(f, 2);
    r->routeFrame(f, SBUS_SOURCE_UDP);         // backup frame
    TEST_ASSERT_EQUAL(SbusRouter::State::FAILSAFE, r->getState());
    test_advance_millis(7);
    make_frame(f, 1);
    r->routeFrame(f, SBUS_SOURCE_DEVICE1);     // 2nd real frame recovers
    TEST_ASSERT_EQUAL(SbusRouter::State::OK, r->getState());
}

void test_timing_keeper_repeats_and_stops_on_timeout() {
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_UDP, 3);
    r->setTimingKeeper(true);
    r->setUdpSourceTimeout(1000);

    uint8_t f[25];
    make_frame(f, 9);
    r->routeFrame(f, SBUS_SOURCE_UDP);
    int sentAfterRoute = out->framesSent;

    r->tick();  // Fresh frame just went out - no repeat due yet
    int base = out->framesSent;

    test_advance_millis(10);
    r->tick();  // <20 ms since last repeat - no output
    TEST_ASSERT_EQUAL(base, out->framesSent);

    test_advance_millis(10);
    r->tick();  // 20 ms reached - repeat fires
    TEST_ASSERT_EQUAL(base + 1, out->framesSent);
    TEST_ASSERT_EQUAL(9, out->lastFrame[1]);
    TEST_ASSERT_TRUE(r->getRepeatedFrames() >= 1);

    // Source dead past the timeout: keeper must stop so the FC sees loss
    test_advance_millis(1500);
    int before = out->framesSent;
    r->tick();
    TEST_ASSERT_EQUAL(before, out->framesSent);
    (void)sentAfterRoute;
}

void test_timing_keeper_silent_on_healthy_link_R3() {
    // R3 fix: real traffic resets the pace clock in routeFrame, so the
    // keeper stays silent while frames flow at their native 14 ms cadence
    // and kicks in only when the stream actually pauses >= 20 ms
    SbusRouter* r = SbusRouter::getInstance();
    r->registerSource(SBUS_SOURCE_UDP, 3);
    r->setTimingKeeper(true);
    r->setUdpSourceTimeout(1000);

    uint8_t f[25];
    make_frame(f, 1);
    r->routeFrame(f, SBUS_SOURCE_UDP);
    uint32_t repeatsBefore = r->getRepeatedFrames();

    // Healthy link: a fresh frame every ~15 ms, tick every 5 ms
    for (int i = 0; i < 21; i++) {
        test_advance_millis(5);
        if (i % 3 == 2) {
            make_frame(f, (uint8_t)(10 + i));
            r->routeFrame(f, SBUS_SOURCE_UDP);
        }
        r->tick();
    }
    TEST_ASSERT_EQUAL(repeatsBefore, r->getRepeatedFrames());  // No padding

    // Stream pauses: 25 ms without frames - the keeper fills the gap once
    test_advance_millis(25);
    r->tick();
    TEST_ASSERT_EQUAL(repeatsBefore + 1, r->getRepeatedFrames());

    // And keeps the 20 ms cadence while the pause lasts
    test_advance_millis(20);
    r->tick();
    TEST_ASSERT_EQUAL(repeatsBefore + 2, r->getRepeatedFrames());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_unregistered_source_is_rejected);
    RUN_TEST(test_invalid_frames_rejected);
    RUN_TEST(test_single_source_passes_failsafe_bits_through);
    RUN_TEST(test_auto_failover_to_fresh_source);
    RUN_TEST(test_anti_flap_blocks_immediate_return);
    RUN_TEST(test_failsafe_source_yields_to_healthy_backup_S6_005);
    RUN_TEST(test_all_sources_failsafe_keeps_priority_order_S6_005);
    RUN_TEST(test_failsafe_source_stays_without_alternative_S6_005);
    RUN_TEST(test_flag_byte_layout_S6_014);
    RUN_TEST(test_state_advances_on_tick_while_source_silent_S6_015);
    RUN_TEST(test_tick_before_any_frame_keeps_state_ok_S6_015);
    RUN_TEST(test_timing_keeper_repeats_carry_failsafe_after_100ms_S6_015);
    RUN_TEST(test_single_frame_in_failsafe_keeps_repeats_flagged_F_002);
    RUN_TEST(test_backup_frames_do_not_count_towards_recovery_F_005);
    RUN_TEST(test_failsafe_state_machine);
    RUN_TEST(test_timing_keeper_repeats_and_stops_on_timeout);
    RUN_TEST(test_timing_keeper_silent_on_healthy_link_R3);
    return UNITY_END();
}
