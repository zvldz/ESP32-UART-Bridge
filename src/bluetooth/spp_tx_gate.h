// SPP TX flow control (Bluedroid callback mode). Pure logic, no ESP-IDF
// dependencies (covered by native tests); the caller provides locking.
//
// esp_spp_write() only queues the data to the BTC task. The result arrives
// later as ESP_SPP_WRITE_EVT (status + congestion flag), and a congested
// RFCOMM channel discards writes issued meanwhile; ESP_SPP_CONG_EVT reports
// the end of congestion. Per the API contract the next write is issued only
// after WRITE_EVT with cong=false, or after CONG_EVT with cong=false.
// One write in flight at a time: WRITE_EVT arrives once the data is in the
// RFCOMM queue, not after it went on air, so this does not limit throughput.
#pragma once

#include <stdint.h>

class SppTxGate {
public:
    // A write whose WRITE_EVT never arrived is given up after this long,
    // otherwise one lost event would stop the output for good
    static constexpr uint32_t STUCK_TIMEOUT_MS = 1000;

    // Reserve the in-flight slot if a write may be issued now
    bool tryAcquire(uint32_t nowMs) {
        if (inFlight && (nowMs - issuedMs) > STUCK_TIMEOUT_MS) {
            inFlight = false;
            stuckResets++;
        }
        if (congested || inFlight) return false;
        inFlight = true;
        issuedMs = nowMs;
        return true;
    }

    // esp_spp_write() rejected the call locally - no WRITE_EVT will follow
    void cancel() { inFlight = false; }

    void onWriteEvent(bool success, bool cong) {
        inFlight = false;
        congested = cong;
        if (!success) failedWrites++;
    }

    void onCongestionEvent(bool cong) { congested = cong; }

    // Connection opened or closed
    void reset() {
        inFlight = false;
        congested = false;
    }

    bool isCongested() const { return congested; }
    uint32_t getFailedWrites() const { return failedWrites; }
    uint32_t getStuckResets() const { return stuckResets; }

private:
    bool congested = false;
    bool inFlight = false;
    uint32_t issuedMs = 0;
    uint32_t failedWrites = 0;  // Writes the stack reported as not sent
    uint32_t stuckResets = 0;
};
