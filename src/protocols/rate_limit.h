#ifndef RATE_LIMIT_H
#define RATE_LIMIT_H

#include <stdint.h>

// Early tolerance: a frame up to this much before its slot still passes
// (source jitter around an interval equal to the frame period)
#define RATE_LIMIT_SLACK_MS 2

// Output rate limiter on a fixed schedule. nextMs is the next allowed send
// time and advances by intervalMs per sent frame, so the average output
// rate matches the configured one even when the source period does not
// divide the interval (14 ms SBUS frames at 50 Hz -> 5 of 7 frames, ~51 Hz;
// measuring from the last send gave ~36 Hz). A source gap longer than one
// interval restarts the schedule instead of releasing a burst.
// intervalMs == 0 disables limiting. Pure logic (covered by native tests).
inline bool rateLimitAllow(uint32_t& nextMs, uint32_t intervalMs, uint32_t now) {
    if (intervalMs == 0) return true;

    // nextMs is never more than interval + slack ahead of now (a frame sent
    // early by the slack); farther means the difference wrapped (no frame for
    // ~24.8 days) - restart like a gap
    int32_t late = (int32_t)(now - nextMs);
    if (late >= (int32_t)intervalMs || late < -(int32_t)(intervalMs + RATE_LIMIT_SLACK_MS)) {
        nextMs = now + intervalMs;  // First frame or after a gap: restart
        return true;
    }
    if (late < -RATE_LIMIT_SLACK_MS) return false;  // Too early

    nextMs += intervalMs;
    return true;
}

#endif // RATE_LIMIT_H
