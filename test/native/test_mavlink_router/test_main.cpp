// Native tests: MavlinkRouter - unicast target selection from the address book.
#include "../stubs/stubs.cpp"

#include <unity.h>
#include "protocols/packet_memory_pool.h"
#include "protocols/mavlink_include.h"
#include "../../../src/protocols/mavlink_router.cpp"

Config config;
DeviceStatistics g_deviceStats;

static MavlinkRouter* router = nullptr;

void setUp() {
    test_set_millis(1000);
    router = new MavlinkRouter();
}

void tearDown() { delete router; }

// A routable MAVLink packet: sender sysId on iface, addressed to targetSys
static ParsedPacket pkt(uint8_t sysId, PhysicalInterface iface, uint8_t targetSys) {
    ParsedPacket p;
    p.protocol = PacketProtocol::MAVLINK;
    p.protocolMsgId = MAVLINK_MSG_ID_COMMAND_LONG;
    p.physicalInterface = iface;
    p.routing.mavlink.sysId = sysId;
    p.routing.mavlink.targetSys = targetSys;
    return p;
}

static void route(ParsedPacket& p) { router->process(&p, 1); }

void test_unicast_to_other_interface() {
    ParsedPacket fc = pkt(1, PHYS_UART1, 0);        // FC seen on UART1
    route(fc);
    ParsedPacket cmd = pkt(255, PHYS_UDP, 1);       // GCS on UDP -> FC
    route(cmd);
    TEST_ASSERT_TRUE(cmd.hints.hasExplicitTarget);
    TEST_ASSERT_EQUAL(physicalInterfaceBit(PHYS_UART1), cmd.hints.targetDevices);
}

void test_target_only_on_arrival_interface_falls_back_to_broadcast_S6_012() {
    // The FC addresses a packet to its own sysid: the only known location of
    // the target is the interface the packet arrived on
    ParsedPacket self = pkt(1, PHYS_UART1, 1);
    route(self);
    TEST_ASSERT_FALSE(self.hints.hasExplicitTarget);
}

void test_target_on_two_interfaces_stays_broadcast() {
    ParsedPacket a = pkt(1, PHYS_UART1, 0);
    route(a);
    ParsedPacket b = pkt(1, PHYS_USB, 0);           // Same sysid also on USB
    route(b);
    ParsedPacket cmd = pkt(255, PHYS_UDP, 1);
    route(cmd);
    TEST_ASSERT_FALSE(cmd.hints.hasExplicitTarget); // Two locations -> broadcast
}

void test_unknown_target_stays_broadcast() {
    ParsedPacket cmd = pkt(255, PHYS_UDP, 9);
    route(cmd);
    TEST_ASSERT_FALSE(cmd.hints.hasExplicitTarget);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_unicast_to_other_interface);
    RUN_TEST(test_target_only_on_arrival_interface_falls_back_to_broadcast_S6_012);
    RUN_TEST(test_target_on_two_interfaces_stays_broadcast);
    RUN_TEST(test_unknown_target_stays_broadcast);
    return UNITY_END();
}
