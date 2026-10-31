// Native tests: rateLimitAllow() - output rate limiter used by all senders
// and CRSF text outputs. The average output rate must match the configured
// one for a source whose frame period does not divide the interval, survive
// source jitter, and not burst after a gap (audit finding S5-036 item 4).
#include <unity.h>
#include "protocols/rate_limit.h"

void setUp() {}
void tearDown() {}

// Feed frames every periodMs (+ optional alternating jitter) for durationMs
static int run(uint32_t intervalMs, uint32_t periodMs, int jitterMs, uint32_t durationMs) {
    uint32_t next = 0;
    int sent = 0;
    int i = 0;
    for (uint32_t t = 1000; t < 1000 + durationMs; t += periodMs, i++) {
        uint32_t now = t + ((i % 2) ? jitterMs : -jitterMs);
        if (rateLimitAllow(next, intervalMs, now)) sent++;
    }
    return sent;
}

void test_disabled_passes_everything() {
    TEST_ASSERT_EQUAL(72, run(0, 14, 0, 1000));
}

void test_50hz_from_14ms_frames_S5_036() {
    // Measuring from the last send gave ~36/s here (every 2nd frame)
    int sent = run(20, 14, 0, 1000);
    TEST_ASSERT_TRUE_MESSAGE(sent >= 49 && sent <= 52, "~50 Hz expected");
}

void test_rates_match_configuration() {
    TEST_ASSERT_INT_WITHIN(2, 30, run(1000 / 30, 14, 0, 1000));
    TEST_ASSERT_INT_WITHIN(2, 20, run(1000 / 20, 14, 0, 1000));
    TEST_ASSERT_INT_WITHIN(1, 10, run(1000 / 10, 14, 0, 1000));
}

void test_interval_equal_to_period_survives_jitter_S5_036() {
    // 70 Hz setting (14 ms) on 14 ms frames with +-1 ms jitter: every frame
    // passes instead of roughly every other one
    TEST_ASSERT_INT_WITHIN(1, 72, run(14, 14, 1, 1000));
}

void test_no_burst_after_gap() {
    uint32_t next = 0;
    TEST_ASSERT_TRUE(rateLimitAllow(next, 20, 1000));
    TEST_ASSERT_TRUE(rateLimitAllow(next, 20, 5000));     // Long gap: restart
    TEST_ASSERT_FALSE(rateLimitAllow(next, 20, 5005));    // Not a backlog burst
    TEST_ASSERT_TRUE(rateLimitAllow(next, 20, 5020));
}

void test_never_exceeds_rate_for_fast_source() {
    // 1 ms source at 50 Hz: slack must not raise the average above the rate
    TEST_ASSERT_INT_WITHIN(1, 50, run(20, 1, 0, 1000));
}

void test_restart_when_difference_wrapped() {
    uint32_t next = 0x80000100u;                           // Far "ahead" after a wrap
    TEST_ASSERT_TRUE(rateLimitAllow(next, 20, 0x00000100u));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_disabled_passes_everything);
    RUN_TEST(test_50hz_from_14ms_frames_S5_036);
    RUN_TEST(test_rates_match_configuration);
    RUN_TEST(test_interval_equal_to_period_survives_jitter_S5_036);
    RUN_TEST(test_no_burst_after_gap);
    RUN_TEST(test_never_exceeds_rate_for_fast_source);
    RUN_TEST(test_restart_when_difference_wrapped);
    return UNITY_END();
}
