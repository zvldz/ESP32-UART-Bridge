#ifndef CRASHLOG_H
#define CRASHLOG_H

#include <Arduino.h>
#include <esp_system.h>
#include <esp_core_dump.h>

// RTC variables for crash logging (survive reset but not power loss)
extern uint32_t g_last_heap;
extern uint32_t g_last_uptime;
extern uint32_t g_min_heap;
extern uint32_t g_last_timestamp;   // Unix epoch at last update (0 = no browser sync)
extern char g_last_version[16];

// Public interface
void crashlog_check_and_save();   // Called from main.cpp on startup
String crashlog_get_json();       // Called from web_api.cpp for display
void crashlog_clear();            // Called from web_api.cpp to clear history

// Helper functions
String crashlog_get_reset_reason_string(esp_reset_reason_t reason);

// Update RTC variables periodically
void crashlog_update_variables();

// Number of recorded crashes (cached; the file is read at most once per boot)
int crashlog_get_total();

// Browser time sync (called once per boot from web API)
void crashlog_sync_time(uint32_t browser_epoch);

#endif // CRASHLOG_H