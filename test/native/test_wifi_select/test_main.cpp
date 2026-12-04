// Native tests: WiFi client network selection after a scan (priority order,
// rotation past networks that used up their attempts, new round when all
// are exhausted, wrong-password networks excluded) - audit finding S5-032.
#include <unity.h>
#include "wifi/wifi_network_select.h"

static const int N = 5;
static const int MAX = 5;

static bool configured[N];
static bool visible[N];
static bool authFailed[N];
static int retries[N];

void setUp() {
    for (int i = 0; i < N; i++) {
        configured[i] = visible[i] = authFailed[i] = false;
        retries[i] = 0;
    }
}

void tearDown() {}

static int pick() {
    return wifiSelectNetwork(configured, visible, authFailed, retries, N, MAX);
}

static void net(int i, bool vis) {
    configured[i] = true;
    visible[i] = vis;
}

void test_priority_order() {
    net(0, true);
    net(1, true);
    TEST_ASSERT_EQUAL(0, pick());
}

void test_invisible_and_unconfigured_skipped() {
    net(0, false);
    net(2, true);
    visible[1] = true;                       // Visible but not configured
    TEST_ASSERT_EQUAL(2, pick());
}

void test_no_candidate() {
    net(0, false);
    TEST_ASSERT_EQUAL(-1, pick());
    net(1, true);
    authFailed[1] = true;
    TEST_ASSERT_EQUAL(-1, pick());
}

void test_exhausted_network_rotates_to_next_S5_032() {
    // #1 visible but failing (weak link): after its attempts the next
    // network gets a turn instead of #1 forever
    net(0, true);
    net(1, true);
    retries[0] = MAX;
    TEST_ASSERT_EQUAL(1, pick());
    TEST_ASSERT_EQUAL(MAX, retries[0]);      // No new round yet
}

void test_all_exhausted_starts_new_round_S5_032() {
    net(0, true);
    net(1, true);
    retries[0] = MAX;
    retries[1] = MAX;
    TEST_ASSERT_EQUAL(0, pick());            // Back to the highest priority
    TEST_ASSERT_EQUAL(0, retries[0]);
    TEST_ASSERT_EQUAL(0, retries[1]);
}

void test_single_network_retried_forever_S5_032() {
    net(0, true);
    for (int round = 0; round < 3; round++) {
        retries[0] = MAX;
        TEST_ASSERT_EQUAL(0, pick());
        TEST_ASSERT_EQUAL(0, retries[0]);
    }
}

void test_wrong_password_network_never_picked() {
    net(0, true);
    net(1, true);
    authFailed[0] = true;
    retries[0] = MAX;
    retries[1] = MAX;
    TEST_ASSERT_EQUAL(1, pick());            // New round among valid ones only
    TEST_ASSERT_EQUAL(MAX, retries[0]);      // Marked network untouched
}

void test_hidden_network_rotation_S5_034() {
    // A hidden network is passed in as visible (the scan never shows it by
    // name): it is tried in priority order and, when absent, rotates out
    // after its attempts like any failing network
    net(0, true);                            // Hidden #1, empty scan
    net(1, true);                            // Visible #2
    TEST_ASSERT_EQUAL(0, pick());
    retries[0] = MAX;                        // Absent: attempts used up
    TEST_ASSERT_EQUAL(1, pick());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_priority_order);
    RUN_TEST(test_invisible_and_unconfigured_skipped);
    RUN_TEST(test_no_candidate);
    RUN_TEST(test_exhausted_network_rotates_to_next_S5_032);
    RUN_TEST(test_all_exhausted_starts_new_round_S5_032);
    RUN_TEST(test_single_network_retried_forever_S5_032);
    RUN_TEST(test_wrong_password_network_never_picked);
    RUN_TEST(test_hidden_network_rotation_S5_034);
    return UNITY_END();
}
