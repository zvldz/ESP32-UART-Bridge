#ifndef RESET_REASON_H
#define RESET_REASON_H

#include <esp_system.h>

// Abnormal reset: the previous session ended by a crash, a watchdog or a
// supply brownout rather than by the user or the firmware itself. One set for
// the crash log, the boot-time serial report and the quick-reset counter
inline bool isAbnormalReset(esp_reset_reason_t reason) {
    return reason == ESP_RST_PANIC ||
           reason == ESP_RST_INT_WDT ||
           reason == ESP_RST_TASK_WDT ||
           reason == ESP_RST_WDT ||
           reason == ESP_RST_BROWNOUT;
}

#endif // RESET_REASON_H
