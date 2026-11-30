// Native tests: MavlinkParser on byte streams built with the project's own
// MAVLink library (mavlink_msg_*_pack): single frames, fragmentation, garbage,
// bad CRC, MAVLink v1, routing targets, RC monitor, bulk detector, and a
// dense burst of small v2 frames (more packets than one parse() call stores).
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <vector>

#define private public
#include "protocols/packet_memory_pool.h"
#include "protocols/mavlink_parser.h"
#undef private
#include "../../../src/protocols/mavlink_parser.cpp"
#include "../../../src/protocols/rc_channels.cpp"

Config config;
DeviceStatistics g_deviceStats;

void test_logs_clear();

static CircularBuffer* buf = nullptr;
static MavlinkParser* parser = nullptr;

static std::vector<uint8_t> to_bytes(mavlink_message_t& msg) {
    std::vector<uint8_t> out(MAVLINK_MAX_PACKET_LEN);
    uint16_t n = mavlink_msg_to_send_buffer(out.data(), &msg);
    out.resize(n);
    return out;
}

static std::vector<uint8_t> heartbeat(uint8_t sys = 1, uint8_t comp = 1) {
    mavlink_message_t m;
    mavlink_msg_heartbeat_pack(sys, comp, &m, MAV_TYPE_QUADROTOR, MAV_AUTOPILOT_ARDUPILOTMEGA,
                               MAV_MODE_FLAG_CUSTOM_MODE_ENABLED, 0, MAV_STATE_STANDBY);
    return to_bytes(m);
}

static std::vector<uint8_t> command_long(uint8_t tsys, uint8_t tcomp) {
    mavlink_message_t m;
    mavlink_msg_command_long_pack(255, 190, &m, tsys, tcomp, MAV_CMD_COMPONENT_ARM_DISARM,
                                  0, 1, 0, 0, 0, 0, 0, 0);
    return to_bytes(m);
}

static std::vector<uint8_t> param_value(uint16_t idx) {
    mavlink_message_t m;
    mavlink_msg_param_value_pack(1, 1, &m, "TEST_PARAM", 1.0f, MAV_PARAM_TYPE_REAL32, 500, idx);
    return to_bytes(m);
}

static void feed(const std::vector<uint8_t>& b) { TEST_ASSERT_EQUAL(b.size(), buf->write(b.data(), b.size())); }

// Run parse() the way the pipeline does until the buffer is empty; collect packets
struct Collected { size_t packets = 0; std::vector<uint32_t> ids; std::vector<uint8_t> tsys; };
static Collected parse_all() {
    Collected c;
    for (int guard = 0; guard < 100 && buf->available() > 0; guard++) {
        ParseResult r = parser->parse(buf, millis());
        for (size_t i = 0; i < r.count; i++) {
            c.ids.push_back(r.packets[i].protocolMsgId);
            c.tsys.push_back(r.packets[i].routing.mavlink.targetSys);
        }
        c.packets += r.count;
        buf->consume(r.bytesConsumed);
        r.free();
        if (r.bytesConsumed == 0) break;
    }
    return c;
}

void setUp() {
    test_set_millis(1000);
    test_logs_clear();
    buf = new CircularBuffer();
    buf->init(1024);
    parser = new MavlinkParser(0);
}

void tearDown() { delete parser; delete buf; }

void test_single_heartbeat() {
    auto hb = heartbeat(7, 3);
    feed(hb);
    ParseResult r = parser->parse(buf, millis());
    TEST_ASSERT_EQUAL(1, r.count);
    TEST_ASSERT_EQUAL(hb.size(), r.packets[0].size);
    TEST_ASSERT_EQUAL_MEMORY(hb.data(), r.packets[0].data, hb.size());  // Re-serialized byte-exact
    TEST_ASSERT_EQUAL(MAVLINK_MSG_ID_HEARTBEAT, r.packets[0].protocolMsgId);
    TEST_ASSERT_EQUAL(7, r.packets[0].routing.mavlink.sysId);
    TEST_ASSERT_EQUAL(3, r.packets[0].routing.mavlink.compId);
    r.free();
}

void test_fragmented_frame_completes_on_later_call() {
    auto hb = heartbeat();
    feed(std::vector<uint8_t>(hb.begin(), hb.begin() + 9));
    Collected a = parse_all();
    TEST_ASSERT_EQUAL(0, a.packets);           // Partial frame: nothing yet
    feed(std::vector<uint8_t>(hb.begin() + 9, hb.end()));
    Collected b = parse_all();
    TEST_ASSERT_EQUAL(1, b.packets);           // Parser state carried across calls
}

void test_garbage_then_frame() {
    feed({0x00, 0x55, 0xAA, 0xFD, 0x01, 0x02});  // incl. a false v2 STX
    feed(heartbeat());
    feed(heartbeat());
    Collected c = parse_all();
    TEST_ASSERT_TRUE(c.packets >= 1);          // Recovers; the false STX may eat the first
}

void test_bad_crc_rejected() {
    auto hb = heartbeat();
    hb[hb.size() - 1] ^= 0xFF;                 // Corrupt CRC
    feed(hb);
    feed(heartbeat());
    Collected c = parse_all();
    TEST_ASSERT_EQUAL(1, c.packets);           // Only the good frame
}

void test_bad_crc_counted_as_detection_error_S6_009() {
    ProtocolStats stats;
    parser->setStats(&stats);
    auto hb = heartbeat();
    hb[hb.size() - 1] ^= 0xFF;                 // Corrupt CRC
    feed(hb);
    feed(heartbeat());
    Collected c = parse_all();
    TEST_ASSERT_EQUAL(1, c.packets);
    TEST_ASSERT_EQUAL(1, stats.detectionErrors);
    TEST_ASSERT_EQUAL(0, stats.consecutiveErrors);  // The good frame ended the streak
    TEST_ASSERT_EQUAL(1, stats.maxConsecutiveErrors);

    // A clean stream adds no errors
    feed(heartbeat());
    parse_all();
    TEST_ASSERT_EQUAL(1, stats.detectionErrors);
}

// A MAVLink 2 message our headers do not define, built the way a newer
// autopilot would (its own CRC_EXTRA seed); channel 3 so the parser's
// channel 0 state is untouched
static std::vector<uint8_t> unknown_v2(uint32_t msgid, uint8_t crcExtra, uint8_t len = 12) {
    mavlink_message_t m;
    memset(&m, 0, sizeof(m));
    m.msgid = msgid;
    for (uint8_t i = 0; i < len; i++) _MAV_PAYLOAD_NON_CONST(&m)[i] = (uint8_t)(i + 1);
    mavlink_finalize_message_chan(&m, 1, 1, MAVLINK_COMM_3, len, len, crcExtra);
    return to_bytes(m);
}

// Unknown IDs are forwarded as received (byte-exact, wire CRC kept), as broadcast
void test_unknown_message_forwarded_byte_exact() {
    TEST_ASSERT_NULL(mavlink_get_msg_entry(60000));
    parser->setRoutingEnabled(true);
    auto u = unknown_v2(60000, 77);
    feed(u);
    feed(heartbeat());
    ParseResult r = parser->parse(buf, millis());
    TEST_ASSERT_EQUAL(2, r.count);
    TEST_ASSERT_EQUAL(60000, r.packets[0].protocolMsgId);
    TEST_ASSERT_EQUAL(u.size(), r.packets[0].size);
    TEST_ASSERT_EQUAL_MEMORY(u.data(), r.packets[0].data, u.size());
    TEST_ASSERT_EQUAL(0, r.packets[0].routing.mavlink.targetSys);
    TEST_ASSERT_EQUAL(MAVLINK_MSG_ID_HEARTBEAT, r.packets[1].protocolMsgId);
    r.free();
}

// Not a detection error
void test_unknown_message_not_counted_as_error() {
    ProtocolStats stats;
    parser->setStats(&stats);
    feed(unknown_v2(60000, 77));
    feed(heartbeat());
    Collected c = parse_all();
    TEST_ASSERT_EQUAL(2, c.packets);
    TEST_ASSERT_EQUAL(0, stats.detectionErrors);
}

// A known message with a bad CRC is still dropped and counted
void test_known_message_with_bad_crc_still_dropped() {
    ProtocolStats stats;
    parser->setStats(&stats);
    auto hb = heartbeat();
    hb[hb.size() - 2] ^= 0x5A;
    feed(hb);
    feed(unknown_v2(60000, 77));
    feed(heartbeat());
    Collected c = parse_all();
    TEST_ASSERT_EQUAL(2, c.packets);   // The unknown one and the good heartbeat
    TEST_ASSERT_EQUAL(1, stats.detectionErrors);
}

// Unknown IDs up to 255 are not forwarded (MAVLink 1 range; keeps line noise out)
void test_unknown_low_id_dropped() {
    uint32_t id = 0;
    for (uint32_t i = 1; i < 256 && !id; i++) if (!mavlink_get_msg_entry(i)) id = i;
    TEST_ASSERT_TRUE(id > 0);
    feed(unknown_v2(id, 77));
    feed(heartbeat());
    Collected c = parse_all();
    TEST_ASSERT_EQUAL(1, c.packets);
    TEST_ASSERT_EQUAL(MAVLINK_MSG_ID_HEARTBEAT, c.ids[0]);
}

void test_routing_targets_extracted_when_enabled() {
    parser->setRoutingEnabled(true);
    feed(command_long(1, 1));
    Collected c = parse_all();
    TEST_ASSERT_EQUAL(1, c.packets);
    TEST_ASSERT_EQUAL(MAVLINK_MSG_ID_COMMAND_LONG, c.ids[0]);
    TEST_ASSERT_EQUAL(1, c.tsys[0]);
}

void test_rc_channels_update_monitor() {
    mavlink_message_t m;
    mavlink_msg_rc_channels_pack(1, 1, &m, 0, 16, 1100, 1200, 1300, 1400, 1500, 1600, 1700, 1800,
                                 1900, 2000, 1000, 1050, 1150, 1250, 1350, 1450, 0, 0, 255);
    feed(to_bytes(m));
    parse_all();
    TEST_ASSERT_EQUAL_UINT16(1100, rcChannels.channels[0]);
    TEST_ASSERT_EQUAL_UINT16(1450, rcChannels.channels[15]);
}

void test_bulk_mode_on_param_burst_and_decay() {
    for (int i = 0; i < 12; i++) feed(param_value(i));   // 12 x 2 = 24 >= ON threshold 20
    parse_all();
    TEST_ASSERT_TRUE(parser->isBurstActive());
    test_advance_millis(3000);                            // Decays 1 per 100 ms
    feed(heartbeat());
    parse_all();
    TEST_ASSERT_FALSE(parser->isBurstActive());
}

void test_dense_burst_of_small_frames_not_lost() {
    // 30 heartbeats (21 B each in v2) arrive back to back. One parse() call
    // sees up to 296 B (~14 frames) and consumes all of it - every complete
    // frame in that window must come out as a packet, none silently dropped.
    const int N = 30;
    for (int i = 0; i < N; i++) feed(heartbeat());
    Collected c = parse_all();
    TEST_ASSERT_EQUAL(N, c.packets);
}

void test_cap_defers_at_frame_boundary_S6_003() {
    // One call with 15 frames buffered: exactly 10 packets out, and the bytes
    // consumed end exactly at the 10th frame - the rest stays for the next call
    auto hb = heartbeat();
    for (int i = 0; i < 15; i++) feed(heartbeat());
    ParseResult r = parser->parse(buf, millis());
    TEST_ASSERT_EQUAL(10, r.count);
    TEST_ASSERT_EQUAL(10 * hb.size(), r.bytesConsumed);
    buf->consume(r.bytesConsumed);
    r.free();
    TEST_ASSERT_EQUAL(5 * hb.size(), buf->available());
    Collected rest = parse_all();
    TEST_ASSERT_EQUAL(5, rest.packets);
}

// Real ArduPilot traffic: 90 s of SITL quad telemetry (sysid 1, 37 message
// types, MAVLink v2) recorded in a Mission Planner tlog, frames only
static std::vector<uint8_t> load_sitl_stream() {
    const char* candidates[] = {"test/native/data/sitl_quad_telemetry_90s.bin",
                                "../data/sitl_quad_telemetry_90s.bin"};
    for (const char* path : candidates) {
        FILE* f = fopen(path, "rb");
        if (!f) continue;
        std::vector<uint8_t> v;
        uint8_t chunk[4096];
        size_t n;
        while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) v.insert(v.end(), chunk, chunk + n);
        fclose(f);
        return v;
    }
    return {};
}

void test_real_ardupilot_stream_byte_exact() {
    std::vector<uint8_t> in = load_sitl_stream();
    if (in.empty()) TEST_IGNORE_MESSAGE("SITL stream data file not found");

    // Feed in UART-FIFO-sized chunks (100 B) and run the parser exhaustively
    // after each chunk, the way the telemetry flow drives it
    std::vector<uint8_t> out;
    size_t frames = 0;
    for (size_t pos = 0; pos < in.size(); pos += 100) {
        size_t n = std::min((size_t)100, in.size() - pos);
        TEST_ASSERT_EQUAL(n, buf->write(&in[pos], n));
        for (int guard = 0; guard < 20 && buf->available() > 0; guard++) {
            ParseResult r = parser->parse(buf, millis());
            for (size_t i = 0; i < r.count; i++)
                out.insert(out.end(), r.packets[i].data, r.packets[i].data + r.packets[i].size);
            frames += r.count;
            buf->consume(r.bytesConsumed);
            r.free();
            if (r.bytesConsumed == 0) break;
        }
        test_advance_millis(1);
    }
    TEST_ASSERT_EQUAL(9957, frames);                    // Every frame recognised
    TEST_ASSERT_EQUAL(in.size(), out.size());           // Nothing lost or added
    TEST_ASSERT_TRUE(in == out);                        // Re-serialised byte-exact, in order
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_single_heartbeat);
    RUN_TEST(test_fragmented_frame_completes_on_later_call);
    RUN_TEST(test_garbage_then_frame);
    RUN_TEST(test_bad_crc_rejected);
    RUN_TEST(test_bad_crc_counted_as_detection_error_S6_009);
    RUN_TEST(test_routing_targets_extracted_when_enabled);
    RUN_TEST(test_rc_channels_update_monitor);
    RUN_TEST(test_bulk_mode_on_param_burst_and_decay);
    RUN_TEST(test_dense_burst_of_small_frames_not_lost);
    RUN_TEST(test_cap_defers_at_frame_boundary_S6_003);
    RUN_TEST(test_real_ardupilot_stream_byte_exact);
    RUN_TEST(test_unknown_message_forwarded_byte_exact);
    RUN_TEST(test_unknown_message_not_counted_as_error);
    RUN_TEST(test_known_message_with_bad_crc_still_dropped);
    RUN_TEST(test_unknown_low_id_dropped);
    return UNITY_END();
}
