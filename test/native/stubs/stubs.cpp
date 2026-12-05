// Shared stub implementations for native host tests:
// fake clock, no-op mutexes with scriptable failures, log capture.
#include "Arduino.h"
#include "freertos/semphr.h"
#include "logging.h"

#include <cstdarg>
#include <vector>

// --- Fake clock ---
static uint64_t fake_micros = 0;

uint32_t millis() { return (uint32_t)(fake_micros / 1000); }
uint32_t micros() { return (uint32_t)fake_micros; }
void test_set_millis(uint32_t ms) { fake_micros = (uint64_t)ms * 1000; }
void test_advance_millis(uint32_t ms) { fake_micros += (uint64_t)ms * 1000; }
void test_advance_micros(uint32_t us) { fake_micros += us; }

// --- Semaphores ---
static int sem_fail_budget = 0;

// Ownership tracking (opt-in): each mutex is distinct and a take of a held
// mutex fails, like a 0-wait take while another task holds it
static bool sem_track = false;
void test_sem_track_ownership(bool on) { sem_track = on; }

SemaphoreHandle_t xSemaphoreCreateMutex() {
    static int dummy;
    if (sem_track) return (SemaphoreHandle_t)new int(0);
    return (SemaphoreHandle_t)&dummy;
}
void vSemaphoreDelete(SemaphoreHandle_t sem) { (void)sem; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t sem, TickType_t timeout) {
    (void)sem; (void)timeout;
    if (sem_fail_budget > 0) { sem_fail_budget--; return pdFALSE; }
    if (sem_track && sem) {
        int* held = (int*)sem;
        if (*held) return pdFALSE;
        *held = 1;
    }
    return pdTRUE;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t sem) {
    if (sem_track && sem) *(int*)sem = 0;
    return pdTRUE;
}
void test_sem_fail_takes(int count) { sem_fail_budget = count; }

// --- Log capture (log_msg declared in src/logging.h) ---
// A suite that tests the real logging.cpp defines NATIVE_STUBS_REAL_LOGGING
#ifndef NATIVE_STUBS_REAL_LOGGING
static std::vector<std::string> captured_logs;

void log_msg(LogLevel level, const char* fmt, ...) {
    (void)level;
    char buf[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    captured_logs.push_back(buf);
}

// Test helpers (declared in test files as extern)
void test_logs_clear() { captured_logs.clear(); }
size_t test_logs_count() { return captured_logs.size(); }
bool test_logs_contain(const char* substr) {
    for (const auto& s : captured_logs) {
        if (s.find(substr) != std::string::npos) return true;
    }
    return false;
}
#endif // NATIVE_STUBS_REAL_LOGGING

// --- LED hooks (src/leds.h) ---
// Last GNSS jamming status passed to the LED, -1 = none
int test_last_jamming_status = -1;
void led_set_jamming_status(uint8_t status) { test_last_jamming_status = status; }
