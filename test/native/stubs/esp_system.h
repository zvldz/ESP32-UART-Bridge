// Minimal esp_system.h stub for native host tests: scriptable reset reason.
#ifndef NATIVE_STUB_ESP_SYSTEM_H
#define NATIVE_STUB_ESP_SYSTEM_H

typedef enum {
    ESP_RST_UNKNOWN, ESP_RST_POWERON, ESP_RST_EXT, ESP_RST_SW, ESP_RST_PANIC,
    ESP_RST_INT_WDT, ESP_RST_TASK_WDT, ESP_RST_WDT, ESP_RST_DEEPSLEEP,
    ESP_RST_BROWNOUT, ESP_RST_SDIO
} esp_reset_reason_t;

inline esp_reset_reason_t& test_reset_reason() {
    static esp_reset_reason_t reason = ESP_RST_POWERON;
    return reason;
}
inline esp_reset_reason_t esp_reset_reason() { return test_reset_reason(); }

#endif
