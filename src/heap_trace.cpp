#include "heap_trace.h"
#include <Arduino.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace {

struct Checkpoint {
    const char* label;
    uint32_t ms;
    uint32_t freeInternal;
    uint32_t largestInternal;
    uint32_t freeDma;
    uint32_t freePsram;
};

constexpr size_t kMaxCheckpoints = 24;
Checkpoint checkpoints[kMaxCheckpoints];
size_t checkpointCount = 0;

}  // namespace

void heapCheckpoint(const char* label) {
    if (checkpointCount >= kMaxCheckpoints) return;
    Checkpoint& c = checkpoints[checkpointCount++];
    c.label = label;
    c.ms = millis();
    c.freeInternal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    c.largestInternal = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    c.freeDma = heap_caps_get_free_size(MALLOC_CAP_DMA);
    c.freePsram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
}

void heapReportToJson(JsonDocument& doc) {
    multi_heap_info_t info;
    heap_caps_get_info(&info, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    JsonObject cur = doc["internal"].to<JsonObject>();
    cur["total"] = heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    cur["free"] = info.total_free_bytes;
    cur["allocated"] = info.total_allocated_bytes;
    cur["largest"] = info.largest_free_block;
    cur["minFree"] = info.minimum_free_bytes;
    cur["blocks"] = info.allocated_blocks;
    doc["dmaFree"] = heap_caps_get_free_size(MALLOC_CAP_DMA);
    doc["psramFree"] = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    doc["psramTotal"] = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);

    // Checkpoints with delta vs previous stage (positive = RAM consumed)
    JsonArray cps = doc["checkpoints"].to<JsonArray>();
    for (size_t i = 0; i < checkpointCount; i++) {
        const Checkpoint& c = checkpoints[i];
        JsonObject o = cps.add<JsonObject>();
        o["stage"] = c.label;
        o["ms"] = c.ms;
        o["free"] = c.freeInternal;
        o["largest"] = c.largestInternal;
        o["used"] = i ? (int32_t)checkpoints[i - 1].freeInternal - (int32_t)c.freeInternal : 0;
        o["dmaFree"] = c.freeDma;
        o["psramFree"] = c.freePsram;
    }

    // Stack high-water marks (free bytes) of known tasks
    // xTaskGetHandle asserts on names >= configMAX_TASK_NAME_LEN, so long names are skipped
    // (UART_Bridge_Task is reported via its handle instead)
    static const char* const kTasks[] = {
        "loopTask", "sender_task", "async_tcp", "wifi", "tiT",
        "sys_evt", "nimble_host", "btController", "BTC_TASK", "mdns", "esp_timer",
        "ipc0", "ipc1", "Tmr Svc", "IDLE0", "IDLE1", "usbd", "TinyUSB", "uart_event",
        "uart_dma_event", "usb_host"
    };
    JsonObject stacks = doc["stackFree"].to<JsonObject>();
    extern TaskHandle_t uartBridgeTaskHandle;
    if (uartBridgeTaskHandle) {
        stacks["UART_Bridge_Task"] = (uint32_t)uxTaskGetStackHighWaterMark(uartBridgeTaskHandle);
    }
    for (const char* name : kTasks) {
        if (strlen(name) >= configMAX_TASK_NAME_LEN) continue;
        TaskHandle_t h = xTaskGetHandle(name);
        if (h) stacks[name] = (uint32_t)uxTaskGetStackHighWaterMark(h);
    }
    doc["taskCount"] = (uint32_t)uxTaskGetNumberOfTasks();
}

String heapReportText(int part) {
    char line[64];
    String out;
    if (part == 0) {
        multi_heap_info_t info;
        heap_caps_get_info(&info, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        snprintf(line, sizeof(line), "total %u\nfree %u\nalloc %u\n",
                 (unsigned)heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)info.total_free_bytes, (unsigned)info.total_allocated_bytes);
        out += line;
        snprintf(line, sizeof(line), "largest %u\nmin %u\nblocks %u\n",
                 (unsigned)info.largest_free_block, (unsigned)info.minimum_free_bytes,
                 (unsigned)info.allocated_blocks);
        out += line;
        snprintf(line, sizeof(line), "dma %u\npsram %u\ntasks %u\n",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
                 (unsigned)uxTaskGetNumberOfTasks());
        out += line;
    } else if (part == 1) {
        for (size_t i = 0; i < checkpointCount; i++) {
            const Checkpoint& c = checkpoints[i];
            int used = i ? (int)checkpoints[i - 1].freeInternal - (int)c.freeInternal : 0;
            snprintf(line, sizeof(line), "%s|%u|%d|%u\n", c.label,
                     (unsigned)c.freeInternal, used, (unsigned)c.largestInternal);
            out += line;
        }
    } else if (part == 2) {
        JsonDocument doc;
        heapReportToJson(doc);
        for (JsonPair kv : doc["stackFree"].as<JsonObject>()) {
            snprintf(line, sizeof(line), "%s %u\n", kv.key().c_str(), kv.value().as<unsigned>());
            out += line;
        }
    }
    return out;
}
