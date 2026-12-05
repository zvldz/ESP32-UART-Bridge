// Boot-stage heap checkpoints and the /api/heap report.
// Based on PR #4 by visilya (https://github.com/zvldz/ESP32-UART-Bridge/pull/4)
#include "heap_report.h"
#include <Arduino.h>
#include <atomic>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

extern TaskHandle_t uartBridgeTaskHandle;

namespace {

struct Checkpoint {
    const char* label;
    uint32_t ms;
    uint32_t freeInternal;
    uint32_t largestInternal;
    uint32_t freeDma;
    uint32_t freePsram;
};

constexpr size_t MAX_CHECKPOINTS = 24;
constexpr uint32_t INTERNAL_CAPS = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;

Checkpoint checkpoints[MAX_CHECKPOINTS];
// Written by the loop task only; the web task reads entries [0, count).
// The release store publishes an entry only after it is filled in
std::atomic<size_t> checkpointCount{0};

// Tasks whose stack headroom is reported, by FreeRTOS task name. Missing
// tasks (role off, board without the feature) are skipped
const char* const STACK_TASKS[] = {
    "loopTask", "sender_task", "async_tcp", "wifi", "tiT", "sys_evt",
    "uart_dma_event", "nimble_host", "btController", "BTC_TASK", "mdns", "usb_host",
};

}  // namespace

void heapCheckpoint(const char* label) {
    size_t n = checkpointCount.load(std::memory_order_relaxed);
    if (n >= MAX_CHECKPOINTS) return;
    Checkpoint& c = checkpoints[n];
    c.label = label;
    c.ms = millis();
    c.freeInternal = heap_caps_get_free_size(INTERNAL_CAPS);
    c.largestInternal = heap_caps_get_largest_free_block(INTERNAL_CAPS);
    c.freeDma = heap_caps_get_free_size(MALLOC_CAP_DMA);
    c.freePsram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    checkpointCount.store(n + 1, std::memory_order_release);
}

void heapCheckpointLate() {
    static uint8_t done = 0;
    uint32_t now = millis();
    if (done == 0 && now >= 10000) {
        heapCheckpoint("running 10 s");
        done = 1;
    } else if (done == 1 && now >= 60000) {
        heapCheckpoint("running 60 s");
        done = 2;
    }
}

void heapReportToJson(JsonDocument& doc) {
    multi_heap_info_t info;
    heap_caps_get_info(&info, INTERNAL_CAPS);
    JsonObject heap = doc["internal"].to<JsonObject>();
    heap["total"] = heap_caps_get_total_size(INTERNAL_CAPS);
    heap["free"] = info.total_free_bytes;
    heap["minFree"] = info.minimum_free_bytes;
    heap["largest"] = info.largest_free_block;
    heap["allocated"] = info.total_allocated_bytes;
    heap["blocks"] = info.allocated_blocks;
    doc["dmaFree"] = heap_caps_get_free_size(MALLOC_CAP_DMA);
    doc["psramFree"] = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    doc["psramTotal"] = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    doc["uptimeMs"] = millis();

    // "used" = internal RAM the stage took (negative: it freed some)
    JsonArray cps = doc["checkpoints"].to<JsonArray>();
    size_t n = checkpointCount.load(std::memory_order_acquire);
    for (size_t i = 0; i < n; i++) {
        const Checkpoint& c = checkpoints[i];
        JsonObject o = cps.add<JsonObject>();
        o["stage"] = c.label;
        o["ms"] = c.ms;
        o["free"] = c.freeInternal;
        o["used"] = i ? (int32_t)checkpoints[i - 1].freeInternal - (int32_t)c.freeInternal : 0;
        o["largest"] = c.largestInternal;
        o["dmaFree"] = c.freeDma;
        o["psramFree"] = c.freePsram;
    }

    // Stack headroom: the smallest free stack each task has had, in bytes
    JsonObject stacks = doc["stackFree"].to<JsonObject>();
    if (uartBridgeTaskHandle) {
        stacks["UART_Bridge_Task"] = (uint32_t)uxTaskGetStackHighWaterMark(uartBridgeTaskHandle);
    }
    for (const char* name : STACK_TASKS) {
        // xTaskGetHandle() asserts on names longer than the FreeRTOS limit
        if (strlen(name) >= configMAX_TASK_NAME_LEN) continue;
        TaskHandle_t h = xTaskGetHandle(name);
        if (h) stacks[name] = (uint32_t)uxTaskGetStackHighWaterMark(h);
    }
    doc["taskCount"] = (uint32_t)uxTaskGetNumberOfTasks();
}
