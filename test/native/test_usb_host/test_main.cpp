// Native tests: USB Host halted-pipe recovery (usb_host.cpp) on a fake IDF USB
// Host controller. The fake keeps transfers in flight until the test completes
// them and counts transfers freed while the controller still owns them (a
// use-after-free on hardware). The host task loop is driven by hand:
// processRecovery() / transmitPendingData() are what one loop pass runs.
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <atomic>
#include <vector>
#include <string>
#include "usb/usb_host.h"   // The fake IDF API (stubs come first on the include path)
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "types.h"
#include "logging.h"
#include "usb/usb_interface.h"

// White-box access to the recovery state
#define private public
#define protected public
#include "usb/usb_host.cpp"
#undef private
#undef protected

UsbMode usbMode = USB_MODE_HOST;

static const uint8_t EP_IN = 0x81;
static const uint8_t EP_OUT = 0x02;
static UsbHost* host = nullptr;

// Configuration: CDC data interface 1 with bulk IN 0x81 and bulk OUT 0x02
static std::vector<uint8_t> cdcConfig() {
    return {
        9, 0x02, 32, 0, 1, 1, 0, 0x80, 50,
        9, 0x04, 1, 0, 2, 0x0A, 0, 0, 0,
        7, 0x05, EP_IN, 0x02, 64, 0, 0,
        7, 0x05, EP_OUT, 0x02, 64, 0, 0,
    };
}

void setUp() {
    fake_usb() = FakeUsbHost();
    fake_usb().config = cdcConfig();
    test_set_millis(1000);
    host = new UsbHost(115200);
    host->initialized = true;
    host->client_handle = (usb_host_client_handle_t)0x10;
}

void tearDown() {
    host->cleanup();
    host->initialized = false;   // end() is not a runtime shutdown, skip it
    delete host;
    host = nullptr;
    TEST_ASSERT_EQUAL_MESSAGE(0, fake_usb().alive, "transfers leaked");
}

static void connect() {
    host->handleDeviceConnection(1);
    TEST_ASSERT_TRUE(host->is_connected);
}

static bool inFlight(usb_transfer_t* t) {
    auto& v = fake_usb().in_flight;
    return std::find(v.begin(), v.end(), t) != v.end();
}

// One OUT transfer in flight
static void startOut() {
    const uint8_t data[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    TEST_ASSERT_EQUAL(8, (int)host->write(data, sizeof(data)));
    host->transmitPendingData();
    TEST_ASSERT_TRUE(host->out_transfer_busy);
    TEST_ASSERT_TRUE(inFlight(host->out_transfer));
}

void test_connect_finds_cdc_and_submits_in() {
    connect();
    TEST_ASSERT_EQUAL_HEX8(EP_IN, host->bulk_in_endpoint);
    TEST_ASSERT_EQUAL_HEX8(EP_OUT, host->bulk_out_endpoint);
    TEST_ASSERT_EQUAL(1, fake_usb().count("claim 1"));
    TEST_ASSERT_TRUE(inFlight(host->in_transfer));
}

// A zero-length descriptor inside the configuration must not loop forever
void test_malformed_descriptor_rejected() {
    fake_usb().config = cdcConfig();
    fake_usb().config[18] = 0;   // First endpoint descriptor: bLength 0
    host->handleDeviceConnection(1);
    TEST_ASSERT_FALSE(host->is_connected);
    TEST_ASSERT_EQUAL(1, fake_usb().count("close 0"));

    fake_usb().config = cdcConfig();
    fake_usb().config[2] = 30;   // wTotalLength cuts the last endpoint
    host->handleDeviceConnection(1);
    TEST_ASSERT_FALSE(host->is_connected);
}

void test_in_received_data_resubmits() {
    connect();
    usb_transfer_t* in = host->in_transfer;
    memcpy(in->data_buffer, "hello", 5);
    fake_usb_complete(in, USB_TRANSFER_STATUS_COMPLETED, 5);
    TEST_ASSERT_EQUAL(5, host->available());
    TEST_ASSERT_EQUAL('h', host->read());
    TEST_ASSERT_TRUE(inFlight(in));
}

// A failed IN transfer halts the pipe: the host task clears it and resubmits
void test_in_error_recovers_pipe() {
    connect();
    usb_transfer_t* in = host->in_transfer;
    fake_usb_complete(in, USB_TRANSFER_STATUS_STALL);
    TEST_ASSERT_TRUE(host->in_recovery_needed);
    TEST_ASSERT_FALSE(inFlight(in));

    host->processRecovery();
    TEST_ASSERT_EQUAL(1, fake_usb().count("halt 129"));
    TEST_ASSERT_EQUAL(1, fake_usb().count("flush 129"));
    TEST_ASSERT_EQUAL(1, fake_usb().count("clear 129"));
    TEST_ASSERT_FALSE(host->in_recovery_needed);
    TEST_ASSERT_TRUE(inFlight(in));
    TEST_ASSERT_EQUAL(1, host->recovery_attempts);

    // The pipe works again: a completed transfer resets the attempt counter
    fake_usb_complete(in, USB_TRANSFER_STATUS_COMPLETED, 1);
    TEST_ASSERT_EQUAL(0, host->recovery_attempts);
}

// A failed clear is retried after the retry delay, not on every loop pass
void test_failed_recovery_retried_after_delay() {
    connect();
    fake_usb_complete(host->in_transfer, USB_TRANSFER_STATUS_ERROR);
    fake_usb().clear_fail = 1;
    host->processRecovery();
    TEST_ASSERT_TRUE(host->in_recovery_needed);
    TEST_ASSERT_EQUAL(1, fake_usb().count("clear 129"));

    test_advance_millis(50);
    host->processRecovery();
    TEST_ASSERT_EQUAL(1, fake_usb().count("clear 129"));

    test_advance_millis(60);
    host->processRecovery();
    TEST_ASSERT_EQUAL(2, fake_usb().count("clear 129"));
    TEST_ASSERT_FALSE(host->in_recovery_needed);
    TEST_ASSERT_TRUE(inFlight(host->in_transfer));
}

// A device whose pipe fails again right after every local recovery is
// re-opened after USB_RECOVERY_MAX_ATTEMPTS, instead of looping forever
void test_repeated_failure_escalates_to_reopen() {
    connect();
    for (int i = 0; i < UsbHost::USB_RECOVERY_MAX_ATTEMPTS; i++) {
        TEST_ASSERT_EQUAL(1, fake_usb().opens);
        fake_usb_complete(host->in_transfer, USB_TRANSFER_STATUS_STALL);
        host->processRecovery();
        test_advance_millis(UsbHost::USB_RECOVERY_RETRY_MS);
    }
    TEST_ASSERT_EQUAL(2, fake_usb().opens);
    TEST_ASSERT_TRUE(host->is_connected);
    TEST_ASSERT_EQUAL(0, host->recovery_attempts);
    TEST_ASSERT_TRUE(inFlight(host->in_transfer));
    TEST_ASSERT_EQUAL(0, fake_usb().freed_in_flight);
}

// A receive-only device never completes OUT, a send-only one never completes
// IN: either direction completing proves the pipe and resets the counter
void test_completed_out_resets_attempts() {
    connect();
    startOut();
    host->recovery_attempts = 3;
    fake_usb_complete(host->out_transfer, USB_TRANSFER_STATUS_COMPLETED, 8);
    TEST_ASSERT_EQUAL(0, host->recovery_attempts);
    TEST_ASSERT_FALSE(host->out_transfer_busy);
}

// Escalation while the healthy OUT pipe still has a transfer queued: both
// pipes are retired and their CANCELED callbacks delivered before cleanup()
// frees the transfers
void test_escalation_never_frees_a_queued_transfer() {
    connect();
    host->recovery_attempts = UsbHost::USB_RECOVERY_MAX_ATTEMPTS - 1;
    test_advance_millis(UsbHost::USB_RECOVERY_RETRY_MS);
    startOut();
    fake_usb_complete(host->in_transfer, USB_TRANSFER_STATUS_STALL);
    host->processRecovery();

    TEST_ASSERT_EQUAL(2, fake_usb().opens);
    TEST_ASSERT_EQUAL(0, fake_usb().freed_in_flight);
    TEST_ASSERT_EQUAL(1, fake_usb().count("flush 2"));
    TEST_ASSERT_FALSE(host->out_transfer_busy);
    TEST_ASSERT_TRUE(host->is_connected);
}

// A failed OUT submit marks the pipe for recovery; recovery re-enables sending
void test_out_submit_failure_recovers() {
    connect();
    const uint8_t data[4] = {9, 8, 7, 6};
    host->write(data, sizeof(data));
    fake_usb().submit_fail = 1;
    host->transmitPendingData();
    TEST_ASSERT_TRUE(host->out_recovery_needed);
    TEST_ASSERT_FALSE(host->out_transfer_busy);

    host->processRecovery();
    TEST_ASSERT_EQUAL(1, fake_usb().count("clear 2"));
    TEST_ASSERT_FALSE(host->out_recovery_needed);
    startOut();
}

// A failed OUT transfer (stall) is recovered the same way
void test_out_stall_recovers() {
    connect();
    startOut();
    fake_usb_complete(host->out_transfer, USB_TRANSFER_STATUS_STALL);
    TEST_ASSERT_TRUE(host->out_recovery_needed);
    host->transmitPendingData();   // Paused while the pipe is halted
    TEST_ASSERT_FALSE(inFlight(host->out_transfer));
    host->processRecovery();
    TEST_ASSERT_FALSE(host->out_recovery_needed);
}

// Device unplugged mid-recovery: DEV_GONE drops the state, nothing is retried
void test_device_gone_stops_recovery() {
    connect();
    fake_usb_complete(host->in_transfer, USB_TRANSFER_STATUS_NO_DEVICE);
    host->in_recovery_needed = true;
    usb_host_client_event_msg_t gone = {};
    gone.event = USB_HOST_CLIENT_EVENT_DEV_GONE;
    UsbHost::clientEventCallback(&gone, host);
    TEST_ASSERT_FALSE(host->is_connected);
    TEST_ASSERT_FALSE(host->in_recovery_needed);
    TEST_ASSERT_NULL(host->in_transfer);

    size_t calls = fake_usb().calls.size();
    host->processRecovery();
    TEST_ASSERT_EQUAL(calls, fake_usb().calls.size());
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_connect_finds_cdc_and_submits_in);
    RUN_TEST(test_malformed_descriptor_rejected);
    RUN_TEST(test_in_received_data_resubmits);
    RUN_TEST(test_in_error_recovers_pipe);
    RUN_TEST(test_failed_recovery_retried_after_delay);
    RUN_TEST(test_repeated_failure_escalates_to_reopen);
    RUN_TEST(test_completed_out_resets_attempts);
    RUN_TEST(test_escalation_never_frees_a_queued_transfer);
    RUN_TEST(test_out_submit_failure_recovers);
    RUN_TEST(test_out_stall_recovers);
    RUN_TEST(test_device_gone_stops_recovery);
    return UNITY_END();
}
