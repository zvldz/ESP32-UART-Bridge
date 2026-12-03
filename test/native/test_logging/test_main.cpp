// Native tests: log output paths of log_msg() (logging.cpp) - the UART3 and
// USB log ports and the UDP log ring, with the real log_msg() instead of the
// capturing one from the shared stubs. A nested log_msg() from inside a port
// write stands in for another task logging while the port is being written
// (mutexes track ownership, a held one cannot be taken).
#define NATIVE_STUBS_REAL_LOGGING
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <string>
#include <vector>
#include <functional>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "types.h"
#include "config.h"
#include "usb/usb_interface.h"
#include "uart/uart_interface.h"
#include "uart/uart_dma.h"
#include "defines.h"
#include "logging.h"

#include "logging.cpp"

SemaphoreHandle_t logMutex = nullptr;
Config config;
SystemState systemState;
UartInterface* device3Serial = nullptr;

// Log port: records what was written; optional hook runs inside write()
struct FakePort {
    std::string out;
    int freeSpace = 4096;
    int writes = 0;
    std::function<void()> onWrite;
    size_t take(const uint8_t* buf, size_t n) {
        writes++;
        out.append((const char*)buf, n);
        freeSpace -= (int)n;
        if (onWrite) { auto hook = onWrite; onWrite = nullptr; hook(); }
        return n;
    }
};

class FakeUart : public UartInterface {
public:
    FakePort port;
    void begin(const UartConfig&, int8_t, int8_t) override {}
    int available() override { return 0; }
    int availableForWrite() override { return port.freeSpace; }
    int read() override { return -1; }
    size_t write(uint8_t c) override { return port.take(&c, 1); }
    size_t write(const uint8_t* b, size_t n) override { return port.take(b, n); }
    void flush() override {}
    void end() override {}
    void setRxBufferSize(size_t) override {}
};

class FakeUsb : public UsbInterface {
public:
    FakePort port;
    void init() override {}
    int available() override { return 0; }
    int availableForWrite() override { return port.freeSpace; }
    int read() override { return -1; }
    size_t write(uint8_t c) override { return port.take(&c, 1); }
    size_t write(const uint8_t* b, size_t n) override { return port.take(b, n); }
    bool connected() override { return true; }
    void flush() override {}
    void end() override {}
};

static FakeUart* uart = nullptr;
static FakeUsb* usb = nullptr;

static bool contains(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

void setUp() {
    static bool once = false;
    if (!once) {
        test_sem_track_ownership(true);
        logMutex = xSemaphoreCreateMutex();
        config.log_level_web = LOG_OFF;
        config.log_level_uart = LOG_DEBUG;
        config.log_level_network = LOG_DEBUG;
        config.device2.role = D2_USB_LOG;
        config.device3.role = D3_UART3_LOG;
        config.device4.role = D4_LOG_NETWORK;
        logging_init();
        once = true;
    }
    uart = new FakeUart();
    usb = new FakeUsb();
    device3Serial = uart;
    logging_init_uart();
    logging_init_usb(usb);
    uart->port = FakePort();   // Drop the init messages
    usb->port = FakePort();
    systemState.networkActive = false;
    udpLogHead = 0;
    udpLogTail = 0;
    test_set_millis(12345);
}

void tearDown() {
    // Detach the ports before deleting them: the next setUp() logs from
    // logging_init_uart() while logUsb would still point at the freed port
    logSerial = nullptr;
    logUsb = nullptr;
    device3Serial = nullptr;
    delete uart;
    delete usb;
}

void test_line_goes_to_both_ports() {
    log_msg(LOG_INFO, "hello %d", 7);
    TEST_ASSERT_EQUAL_STRING("[12.3s][INF] hello 7\r\n", uart->port.out.c_str());
    TEST_ASSERT_EQUAL_STRING("[12.3s][INF] hello 7\r\n", usb->port.out.c_str());
}

void test_level_filter() {
    config.log_level_uart = LOG_WARNING;
    log_msg(LOG_INFO, "quiet");
    log_msg(LOG_ERROR, "loud");
    config.log_level_uart = LOG_DEBUG;
    TEST_ASSERT_FALSE(contains(uart->port.out, "quiet"));
    TEST_ASSERT_TRUE(contains(uart->port.out, "loud"));
}

// A port without room for the whole line skips it (no blocking, no partial
// line); the other port still gets it
void test_port_without_room_skips_whole_line() {
    uart->port.freeSpace = 10;
    log_msg(LOG_INFO, "does not fit");
    TEST_ASSERT_EQUAL(0, uart->port.writes);
    TEST_ASSERT_TRUE(contains(usb->port.out, "does not fit"));
}

// Another task logs while the USB port is being written: that line is skipped
// on USB only, UART3 still gets it
void test_busy_usb_port_does_not_cost_uart_line() {
    usb->port.onWrite = [] { log_msg(LOG_INFO, "nested"); };
    log_msg(LOG_INFO, "outer");
    TEST_ASSERT_TRUE(contains(uart->port.out, "outer"));
    TEST_ASSERT_TRUE(contains(uart->port.out, "nested"));
    TEST_ASSERT_TRUE(contains(usb->port.out, "outer"));
    TEST_ASSERT_FALSE(contains(usb->port.out, "nested"));
}

// Same the other way round
void test_busy_uart_port_does_not_cost_usb_line() {
    uart->port.onWrite = [] { log_msg(LOG_INFO, "nested"); };
    log_msg(LOG_INFO, "outer");
    TEST_ASSERT_FALSE(contains(uart->port.out, "nested"));
    TEST_ASSERT_TRUE(contains(usb->port.out, "nested"));
    TEST_ASSERT_TRUE(contains(usb->port.out, "outer"));
}

// Ring contents from tail to head
static std::string udpRing() {
    std::string s;
    for (int i = udpLogTail; i != udpLogHead; i = (i + 1) % UDP_LOG_BUFFER_SIZE) {
        s.push_back((char)udpLogBuffer[i]);
    }
    return s;
}

void test_udp_ring_only_when_network_active() {
    log_msg(LOG_INFO, "offline");
    TEST_ASSERT_EQUAL(0, (int)udpRing().size());
    systemState.networkActive = true;
    log_msg(LOG_INFO, "online");
    TEST_ASSERT_EQUAL_STRING("[12.3s][INF] online\n", udpRing().c_str());
}

// A full ring takes whole lines only: what is stored is a sequence of complete
// lines, never a line cut at the end (it would be glued to the next one)
void test_udp_ring_stores_whole_lines_only() {
    systemState.networkActive = true;
    TEST_ASSERT_NOT_NULL(udpLogBuffer);
    for (int i = 0; i < 200; i++) {
        log_msg(LOG_DEBUG, "line %03d of the network log", i);
    }
    std::string ring = udpRing();
    TEST_ASSERT_TRUE(ring.size() > UDP_LOG_BUFFER_SIZE - 64);
    TEST_ASSERT_EQUAL('\n', ring.back());

    size_t pos = 0;
    int n = 0;
    while (pos < ring.size()) {
        size_t end = ring.find('\n', pos);
        char expected[80];
        snprintf(expected, sizeof(expected), "[12.3s][DBG] line %03d of the network log", n++);
        TEST_ASSERT_EQUAL_STRING(expected, ring.substr(pos, end - pos).c_str());
        pos = end + 1;
    }

    // The drain frees the first line: the next line fits again, whole
    size_t first = ring.find('\n') + 1;
    udpLogTail = (udpLogTail + (int)first) % UDP_LOG_BUFFER_SIZE;
    log_msg(LOG_DEBUG, "after drain");
    ring = udpRing();
    TEST_ASSERT_TRUE(ring.size() >= 25);
    TEST_ASSERT_EQUAL_STRING("[12.3s][DBG] after drain\n", ring.substr(ring.size() - 25).c_str());
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_line_goes_to_both_ports);
    RUN_TEST(test_level_filter);
    RUN_TEST(test_port_without_room_skips_whole_line);
    RUN_TEST(test_busy_usb_port_does_not_cost_uart_line);
    RUN_TEST(test_busy_uart_port_does_not_cost_usb_line);
    RUN_TEST(test_udp_ring_only_when_network_active);
    RUN_TEST(test_udp_ring_stores_whole_lines_only);
    return UNITY_END();
}
