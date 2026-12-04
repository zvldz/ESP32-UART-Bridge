// Native tests: ProtocolPipeline::setupFlows - which data flows each role
// combination creates. A matrix over every D1 x D2 x D3 x D4 role checks the
// structural invariants (one reader per input buffer, flow table bound);
// targeted cases pin the Stage 4 fixes (S4-005/006/007/009/010).
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <string>
#include <vector>

#define private public
#define protected public
#include "protocols/packet_memory_pool.h"
#include "protocols/protocol_pipeline.h"
#include "../../../src/protocols/protocol_pipeline.cpp"
#include "../../../src/protocols/sbus_router.cpp"
#undef private
#undef protected
#include "../../../src/protocols/rc_channels.cpp"
#include "../../../src/uart/uart1_tx_service.cpp"
#include "../../../src/protocols/uart1_sender.cpp"
#include "../../../src/protocols/mavlink_router.cpp"
#include "../../../src/protocols/mavlink_parser.cpp"

// Firmware globals (main.cpp / device_stats.cpp) and the WiFi status hook
Config config;
DeviceStatistics g_deviceStats;
UartInterface* uartBridgeSerial = nullptr;
AsyncUDP* udpTransport = nullptr;
bool wifiIsReady() { return false; }

void test_logs_clear();
bool test_logs_contain(const char* substr);

static CircularBuffer bufs[8];
static BridgeContext ctx;

static void reset_ctx() {
    memset(&ctx, 0, sizeof(ctx));
    CircularBuffer** slots[] = {
        &ctx.buffers.uart1InputBuffer, &ctx.buffers.logBuffer, &ctx.buffers.udpRxBuffer,
        &ctx.buffers.usbInputBuffer, &ctx.buffers.udpInputBuffer, &ctx.buffers.uart2InputBuffer,
        &ctx.buffers.uart3InputBuffer, &ctx.buffers.btInputBuffer};
    for (int i = 0; i < 8; i++) *slots[i] = &bufs[i];  // Every buffer present
}

static void set_roles(int d1, int d2, int d3, int d4, int proto = PROTOCOL_NONE) {
    config.device1.role = d1;
    config.device2.role = d2;
    config.device3.role = d3;
    config.device4.role = d4;
    config.protocolOptimization = proto;
}

// Build flows for the current config into a fresh pipeline
static ProtocolPipeline* build() {
    test_logs_clear();
    reset_ctx();
    ProtocolPipeline* p = new ProtocolPipeline(&ctx);
    p->setupFlows(&config);
    return p;
}

static int readers_of(ProtocolPipeline* p, CircularBuffer* b) {
    int n = 0;
    for (size_t i = 0; i < p->activeFlows; i++) if (p->flows[i].inputBuffer == b) n++;
    return n;
}

static bool has_flow(ProtocolPipeline* p, const char* name) {
    for (size_t i = 0; i < p->activeFlows; i++)
        if (p->flows[i].name && strcmp(p->flows[i].name, name) == 0) return true;
    return false;
}

void setUp() {
    test_set_millis(1000);
    delete SbusRouter::instance;
    SbusRouter::instance = nullptr;
}

void tearDown() {}

// --- Matrix over all role combinations ---

void test_matrix_one_reader_per_buffer_and_table_bound() {
    const int protos[] = {PROTOCOL_NONE, PROTOCOL_MAVLINK, PROTOCOL_NMEA};
    int combos = 0;
    std::vector<std::string> violations;
    for (int d1 = 0; d1 <= 2; d1++)
    for (int d2 = 0; d2 <= 8; d2++)
    for (int d3 = 0; d3 <= 6; d3++)
    for (int d4 = 0; d4 <= 6; d4++)
    for (int proto : protos) {
        set_roles(d1, d2, d3, d4, proto);
        ProtocolPipeline* p = build();
        combos++;
        char tag[64];
        snprintf(tag, sizeof(tag), "D1=%d D2=%d D3=%d D4=%d proto=%d", d1, d2, d3, d4, proto);
        if (p->activeFlows > ProtocolPipeline::MAX_FLOWS || test_logs_contain("Flow table full"))
            violations.push_back(std::string(tag) + ": flow table overflow");
        CircularBuffer* all[] = {&bufs[0], &bufs[1], &bufs[2], &bufs[3],
                                 &bufs[4], &bufs[5], &bufs[6], &bufs[7]};
        for (CircularBuffer* b : all) {
            if (readers_of(p, b) > 1) {
                char m[160];
                snprintf(m, sizeof(m), "%s: buffer #%d has %d readers", tag,
                         (int)(b - bufs), readers_of(p, b));
                violations.push_back(m);
            }
        }
        delete p;
    }
    if (!violations.empty()) {
        std::string msg = std::to_string(violations.size()) + " violations, first: " + violations[0];
        for (size_t i = 1; i < violations.size() && i < 6; i++) printf("  also: %s\n", violations[i].c_str());
        TEST_FAIL_MESSAGE(msg.c_str());
    }
    TEST_ASSERT_EQUAL(3 * 9 * 7 * 7 * 3, combos);
}

// --- Targeted Stage 4 regressions ---

void test_d2_sbus_in_single_flow_S4_010() {
    set_roles(D1_UART1, D2_SBUS_IN, D3_NONE, D4_NONE);
    ProtocolPipeline* p = build();
    TEST_ASSERT_EQUAL(1, readers_of(p, ctx.buffers.uart2InputBuffer));
    delete p;
}

void test_no_crsf_reverse_flows_S4_005() {
    set_roles(D1_CRSF_IN, D2_USB_CRSF_BRIDGE, D3_CRSF_BRIDGE, D4_NONE);
    ProtocolPipeline* p = build();
    TEST_ASSERT_FALSE(has_flow(p, "USB_CRSF_Reverse"));
    TEST_ASSERT_FALSE(has_flow(p, "UART3_CRSF_Reverse"));
    TEST_ASSERT_EQUAL(0, readers_of(p, ctx.buffers.usbInputBuffer));
    TEST_ASSERT_EQUAL(0, readers_of(p, ctx.buffers.uart3InputBuffer));
    delete p;
}

void test_sbus_udp_tx_has_no_second_reader_S4_006() {
    const int sources[][3] = {{D1_SBUS_IN, D2_NONE, D3_NONE},
                              {D1_UART1, D2_SBUS_IN, D3_NONE},
                              {D1_UART1, D2_NONE, D3_SBUS_IN}};
    for (auto& s : sources) {
        set_roles(s[0], s[1], s[2], D4_SBUS_UDP_TX);
        ProtocolPipeline* p = build();
        TEST_ASSERT_FALSE(has_flow(p, "SBUS_UDP_Output"));
        CircularBuffer* src = (s[0] == D1_SBUS_IN) ? ctx.buffers.uart1InputBuffer
                            : (s[1] == D2_SBUS_IN) ? ctx.buffers.uart2InputBuffer
                                                   : ctx.buffers.uart3InputBuffer;
        TEST_ASSERT_EQUAL(1, readers_of(p, src));
        delete p;
    }
}

void test_sbus_out_without_input_creates_no_eater_S4_007() {
    set_roles(D1_UART1, D2_SBUS_OUT, D3_NONE, D4_NONE);
    ProtocolPipeline* p = build();
    TEST_ASSERT_FALSE(has_flow(p, "SBUS_Output"));
    delete p;
}

void test_sbus_flows_route_only_via_router_S4_009() {
    // Three inputs (D1, D2, UDP) feeding a physical SBUS_OUT on D3
    set_roles(D1_SBUS_IN, D2_SBUS_IN, D3_SBUS_OUT, D4_SBUS_UDP_RX);
    ProtocolPipeline* p = build();
    int sbusFlows = 0;
    for (size_t i = 0; i < p->activeFlows; i++) {
        if (strcmp(p->flows[i].parser->getName(), "SBUS_Fast") == 0) {
            sbusFlows++;
            TEST_ASSERT_EQUAL_MESSAGE(0, p->flows[i].senderMask, p->flows[i].name);
        }
    }
    TEST_ASSERT_EQUAL(3, sbusFlows);  // D1, D2, UDP - one each, all via the router
    delete p;
}

void test_udp_sbus_input_without_physical_sbus_out_S4_018() {
    // SBUS received over WiFi must reach text outputs too (USB text here;
    // BT/BLE text alike): the router registers UDP as a source whenever
    // D4_SBUS_UDP_RX is set, so the flow feeding it must exist as well
    set_roles(D1_UART1, D2_USB_SBUS_TEXT, D3_NONE, D4_SBUS_UDP_RX);
    ProtocolPipeline* p = build();
    TEST_ASSERT_EQUAL(1, readers_of(p, ctx.buffers.udpInputBuffer));
    delete p;
}

static ProtocolParser* parser_of(ProtocolPipeline* p, const char* name) {
    for (size_t i = 0; i < p->activeFlows; i++)
        if (p->flows[i].name && strcmp(p->flows[i].name, name) == 0) return p->flows[i].parser;
    return nullptr;
}

void test_nmea_tcp_server_flows() {
    // NMEA from Device 1 goes to the Device 4 slot; client data comes back
    // through the Device 4 input flow, NMEA-filtered or raw (UBX, RTCM)
    set_roles(D1_UART1, D2_NONE, D3_NONE, D4_NMEA_TCP, PROTOCOL_NMEA);
    config.nmeaTcpInputFilter = true;
    ProtocolPipeline* p = build();
    TEST_ASSERT_TRUE(has_flow(p, "UDP_Input"));
    TEST_ASSERT_EQUAL_STRING("NMEA", parser_of(p, "UDP_Input")->getName());
    TEST_ASSERT_EQUAL_STRING("NMEA", parser_of(p, "Telemetry")->getName());
    bool telemetryToD4 = false;
    for (size_t i = 0; i < p->activeFlows; i++)
        if (strcmp(p->flows[i].name, "Telemetry") == 0)
            telemetryToD4 = p->flows[i].senderMask & (1 << IDX_DEVICE4);
    TEST_ASSERT_TRUE(telemetryToD4);
    delete p;

    config.nmeaTcpInputFilter = false;
    p = build();
    TEST_ASSERT_EQUAL_STRING("RAW", parser_of(p, "UDP_Input")->getName());
    delete p;
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_matrix_one_reader_per_buffer_and_table_bound);
    RUN_TEST(test_d2_sbus_in_single_flow_S4_010);
    RUN_TEST(test_no_crsf_reverse_flows_S4_005);
    RUN_TEST(test_sbus_udp_tx_has_no_second_reader_S4_006);
    RUN_TEST(test_sbus_out_without_input_creates_no_eater_S4_007);
    RUN_TEST(test_sbus_flows_route_only_via_router_S4_009);
    RUN_TEST(test_udp_sbus_input_without_physical_sbus_out_S4_018);
    RUN_TEST(test_nmea_tcp_server_flows);
    return UNITY_END();
}
