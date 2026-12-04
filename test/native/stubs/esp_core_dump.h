// Core dump stub for native host tests: the summary returned by
// esp_core_dump_get_summary() is scripted by the test.
#ifndef NATIVE_STUB_ESP_CORE_DUMP_H
#define NATIVE_STUB_ESP_CORE_DUMP_H

#include <cstdint>
#include <cstring>
#include "esp_err.h"

typedef struct {
    uint32_t exc_cause;
    uint32_t exc_vaddr;
} esp_core_dump_summary_extra_info_t;

typedef struct {
    uint32_t bt[16];
    uint32_t depth;
    bool corrupted;
} esp_core_dump_bt_info_t;

typedef struct {
    uint32_t exc_pc;
    char exc_task[16];
    esp_core_dump_summary_extra_info_t ex_info;
    esp_core_dump_bt_info_t exc_bt_info;
} esp_core_dump_summary_t;

struct TestCoreDump {
    bool present = false;
    esp_core_dump_summary_t summary{};
    int erased = 0;
};
inline TestCoreDump& test_core_dump() { static TestCoreDump d; return d; }

inline esp_err_t esp_core_dump_get_summary(esp_core_dump_summary_t* out) {
    if (!test_core_dump().present) return ESP_FAIL;
    *out = test_core_dump().summary;
    return ESP_OK;
}
inline esp_err_t esp_core_dump_image_erase() {
    test_core_dump().present = false;
    test_core_dump().erased++;
    return ESP_OK;
}

#endif
