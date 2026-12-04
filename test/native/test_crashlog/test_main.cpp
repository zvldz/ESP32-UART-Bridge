// Native tests: crash log (crashlog.cpp) on an in-memory LittleFS and a
// scripted core dump. Each namespace is a separate copy of crashlog.cpp with
// fresh statics, i.e. one "boot"; the RTC variables are carried between boots
// by hand (they survive a reset on the chip), the file system keeps its
// contents like real flash.
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <esp_core_dump.h>
#include "logging.h"
#include "defines.h"
#include "reset_reason.h"

#undef CRASHLOG_H  // Re-declare the API inside each boot namespace
namespace boot1 {
#include "crashlog.cpp"
}
#undef CRASHLOG_H  // Re-declare the API inside each boot namespace
namespace boot2 {
#include "crashlog.cpp"
}
#undef CRASHLOG_H  // Re-declare the API inside each boot namespace
namespace boot3 {
#include "crashlog.cpp"
}
#undef CRASHLOG_H
namespace boot4 {
#include "crashlog.cpp"
}

// Copy RTC_NOINIT values from one boot to the next (a reset keeps them)
#define CARRY_RTC(from, to) do { \
    to::g_last_heap = from::g_last_heap; to::g_last_uptime = from::g_last_uptime; \
    to::g_min_heap = from::g_min_heap; to::g_last_timestamp = from::g_last_timestamp; \
    memcpy(to::g_last_version, from::g_last_version, sizeof(to::g_last_version)); } while (0)

void setUp() {
    test_fs_files().clear();
    test_core_dump() = TestCoreDump();
    test_reset_reason() = ESP_RST_POWERON;
    test_set_millis(0);
    test_free_heap() = 200000;
}
void tearDown() {}

static JsonDocument readLog() {
    JsonDocument doc;
    TEST_ASSERT_TRUE_MESSAGE(test_fs_files().count(CRASHLOG_FILE_PATH) > 0, "no crash log file");
    TEST_ASSERT_FALSE(deserializeJson(doc, test_fs_files()[CRASHLOG_FILE_PATH]));
    return doc;
}

static void scriptCoreDump(uint32_t depth) {
    TestCoreDump& d = test_core_dump();
    d.present = true;
    d.summary.exc_pc = 0x400d1234;
    strcpy(d.summary.exc_task, "bridge");
    d.summary.ex_info.exc_cause = 0x1c;
    d.summary.ex_info.exc_vaddr = 0xdeadbeef;
    for (uint32_t i = 0; i < 16; i++) d.summary.exc_bt_info.bt[i] = 0x40080000 + i * 4;
    d.summary.exc_bt_info.depth = depth;
    d.summary.exc_bt_info.corrupted = false;
}

void test_normal_boot_writes_nothing() {
    test_reset_reason() = ESP_RST_POWERON;
    boot1::crashlog_check_and_save();
    test_reset_reason() = ESP_RST_SW;
    boot1::crashlog_check_and_save();
    test_reset_reason() = ESP_RST_EXT;
    boot1::crashlog_check_and_save();
    TEST_ASSERT_EQUAL(0, (int)test_fs_files().count(CRASHLOG_FILE_PATH));
}

void test_panic_with_coredump() {
    scriptCoreDump(5);
    boot1::g_last_uptime = 120;
    boot1::g_last_heap = 150000;
    boot1::g_min_heap = 90000;
    boot1::g_last_timestamp = 1800000000;
    strcpy(boot1::g_last_version, "2.30.0-alpha");
    test_reset_reason() = ESP_RST_PANIC;
    boot1::crashlog_check_and_save();

    JsonDocument doc = readLog();
    TEST_ASSERT_EQUAL(1, doc["total"].as<int>());
    JsonObject e = doc["entries"][0];
    TEST_ASSERT_EQUAL(1, e["num"].as<int>());
    TEST_ASSERT_EQUAL_STRING("PANIC", e["reason"]);
    TEST_ASSERT_EQUAL(120, e["uptime"].as<int>());
    TEST_ASSERT_EQUAL(150000, e["heap"].as<int>());
    TEST_ASSERT_EQUAL(90000, e["min_heap"].as<int>());
    TEST_ASSERT_EQUAL_UINT32(1800000000u, e["time"].as<uint32_t>());
    TEST_ASSERT_EQUAL_STRING("2.30.0-alpha", e["version"]);
    TEST_ASSERT_EQUAL_STRING("0x400d1234", e["panic"]["pc"]);
    TEST_ASSERT_EQUAL_STRING("bridge", e["panic"]["task"]);
    TEST_ASSERT_EQUAL_STRING("0x0000001c", e["panic"]["excause"]);
    TEST_ASSERT_EQUAL_STRING("0xdeadbeef", e["panic"]["excvaddr"]);
    TEST_ASSERT_EQUAL(5, (int)e["panic"]["backtrace"].size());
    TEST_ASSERT_EQUAL_STRING("0x40080000", e["panic"]["backtrace"][0]);
    TEST_ASSERT_TRUE(e["panic"]["truncated"].isNull());
    TEST_ASSERT_EQUAL(1, test_core_dump().erased);
}

// Garbage RTC values (power loss) are logged as 0, not as random numbers
void test_garbage_rtc_values_logged_as_zero() {
    boot1::g_last_uptime = 0xA5A5A5A5;
    boot1::g_last_heap = 0xA5A5A5A5;
    boot1::g_min_heap = 0xA5A5A5A5;
    boot1::g_last_timestamp = 12345;
    memset(boot1::g_last_version, 0xA5, sizeof(boot1::g_last_version));
    test_reset_reason() = ESP_RST_TASK_WDT;
    boot1::crashlog_check_and_save();

    JsonDocument doc = readLog();
    JsonObject e = doc["entries"][0];
    TEST_ASSERT_EQUAL_STRING("TASK_WDT", e["reason"]);
    TEST_ASSERT_EQUAL(0, e["uptime"].as<int>());
    TEST_ASSERT_EQUAL(0, e["heap"].as<int>());
    TEST_ASSERT_EQUAL(0, e["min_heap"].as<int>());
    TEST_ASSERT_EQUAL(0, e["time"].as<int>());
    TEST_ASSERT_TRUE(e["version"].isNull());
    TEST_ASSERT_TRUE(e["panic"].isNull());
}

// A brownout is an abnormal reset and gets an entry
void test_brownout_recorded() {
    test_reset_reason() = ESP_RST_BROWNOUT;
    boot1::crashlog_check_and_save();
    JsonDocument doc = readLog();
    TEST_ASSERT_EQUAL(1, doc["total"].as<int>());
    TEST_ASSERT_EQUAL_STRING("BROWNOUT", doc["entries"][0]["reason"]);
}

// 11 crashes keep the 10 newest entries, in order, and the running total
void test_rotation_drops_oldest() {
    for (int i = 0; i < 11; i++) {
        test_reset_reason() = ESP_RST_PANIC;
        boot1::crashlog_check_and_save();
    }
    JsonDocument doc = readLog();
    TEST_ASSERT_EQUAL(11, doc["total"].as<int>());
    JsonArray entries = doc["entries"];
    TEST_ASSERT_EQUAL(CRASHLOG_MAX_ENTRIES, (int)entries.size());
    for (int i = 0; i < CRASHLOG_MAX_ENTRIES; i++) {
        TEST_ASSERT_EQUAL(i + 2, entries[i]["num"].as<int>());
    }
}

// A full log (10 entries with 16-deep backtraces) stays under the size guard,
// so the next crash rotates instead of wiping the history
void test_full_log_with_backtraces_not_wiped() {
    strcpy(boot1::g_last_version, "2.30.0-alpha");
    for (int i = 0; i < 12; i++) {
        scriptCoreDump(16);
        boot1::g_last_uptime = 31536000;
        boot1::g_last_heap = 1048576;
        boot1::g_last_timestamp = 1800000000;
        test_reset_reason() = ESP_RST_INT_WDT;
        boot1::crashlog_check_and_save();
        strcpy(boot1::g_last_version, "2.30.0-alpha");
    }
    JsonDocument doc = readLog();
    TEST_ASSERT_EQUAL(12, doc["total"].as<int>());
    TEST_ASSERT_EQUAL(CRASHLOG_MAX_ENTRIES, (int)doc["entries"].size());
    TEST_ASSERT_EQUAL(3, doc["entries"][0]["num"].as<int>());
    TEST_ASSERT_TRUE(doc["entries"][9]["panic"]["truncated"].as<bool>());
    TEST_ASSERT_EQUAL(16, (int)doc["entries"][9]["panic"]["backtrace"].size());
    TEST_ASSERT_TRUE(test_fs_files()[CRASHLOG_FILE_PATH].size() <= CRASHLOG_MAX_FILE_SIZE);
}

void test_corrupted_file_reinitialized() {
    test_fs_files()[CRASHLOG_FILE_PATH] = "{\"total\":5,\"entries\":[{\"num\":";
    test_reset_reason() = ESP_RST_PANIC;
    boot1::crashlog_check_and_save();
    JsonDocument doc = readLog();
    TEST_ASSERT_EQUAL(1, doc["total"].as<int>());
    TEST_ASSERT_EQUAL(1, (int)doc["entries"].size());
}

void test_oversized_file_reinitialized() {
    test_fs_files()[CRASHLOG_FILE_PATH] = std::string(CRASHLOG_MAX_FILE_SIZE + 1, ' ');
    test_reset_reason() = ESP_RST_PANIC;
    boot1::crashlog_check_and_save();
    JsonDocument doc = readLog();
    TEST_ASSERT_EQUAL(1, doc["total"].as<int>());
    TEST_ASSERT_EQUAL(1, (int)doc["entries"].size());
}

// At boot the RTC values are refreshed for the new session: a crash before the
// first periodic update is logged with this session's uptime, not the last one
void test_boot_refreshes_rtc_values() {
    test_set_millis(1000);
    boot1::crashlog_sync_time(1800000000);
    test_advance_millis(600000);
    boot1::crashlog_update_variables();
    TEST_ASSERT_EQUAL_UINT32(601, boot1::g_last_uptime);
    TEST_ASSERT_EQUAL_UINT32(1800000600u, boot1::g_last_timestamp);

    // Reboot (normal): the new session starts with its own values
    CARRY_RTC(boot1, boot2);
    test_set_millis(3000);
    test_free_heap() = 180000;
    test_reset_reason() = ESP_RST_SW;
    boot2::crashlog_check_and_save();
    TEST_ASSERT_EQUAL_UINT32(3, boot2::g_last_uptime);
    TEST_ASSERT_EQUAL_UINT32(180000, boot2::g_last_heap);
    TEST_ASSERT_EQUAL_UINT32(180000, boot2::g_min_heap);
    TEST_ASSERT_EQUAL_UINT32(0, boot2::g_last_timestamp);
    TEST_ASSERT_EQUAL_STRING(DEVICE_VERSION, boot2::g_last_version);

    // It crashes before the first periodic update: the entry carries uptime 3, no time
    CARRY_RTC(boot2, boot3);
    test_set_millis(500);
    test_reset_reason() = ESP_RST_PANIC;
    boot3::crashlog_check_and_save();
    JsonDocument doc = readLog();
    JsonObject e = doc["entries"][0];
    TEST_ASSERT_EQUAL(3, e["uptime"].as<int>());
    TEST_ASSERT_EQUAL(0, e["time"].as<int>());
}

// The total is read from the file once, then served from the cache; a new crash
// and a clear update the cache
void test_total_cache() {
    test_fs_files()[CRASHLOG_FILE_PATH] = "{\"total\":3,\"entries\":[]}";
    TEST_ASSERT_EQUAL(3, boot2::crashlog_get_total());
    test_fs_files()[CRASHLOG_FILE_PATH] = "{\"total\":7,\"entries\":[]}";
    TEST_ASSERT_EQUAL(3, boot2::crashlog_get_total());

    boot2::crashlog_clear();
    TEST_ASSERT_EQUAL(0, boot2::crashlog_get_total());
    TEST_ASSERT_EQUAL(0, readLog()["total"].as<int>());

    test_reset_reason() = ESP_RST_WDT;
    boot2::crashlog_check_and_save();
    TEST_ASSERT_EQUAL(1, boot2::crashlog_get_total());
}

// No file yet: the total is 0 (and stays cached without a file)
void test_total_without_file() {
    TEST_ASSERT_EQUAL(0, boot4::crashlog_get_total());
}

void test_get_json() {
    TEST_ASSERT_EQUAL_STRING("{\"total\":0,\"entries\":[]}", boot1::crashlog_get_json().c_str());
    test_reset_reason() = ESP_RST_PANIC;
    boot1::crashlog_check_and_save();
    JsonDocument doc;
    TEST_ASSERT_FALSE(deserializeJson(doc, boot1::crashlog_get_json().c_str()));
    TEST_ASSERT_EQUAL(1, doc["total"].as<int>());

    // A failed read returns the empty fallback but keeps the file: the failure
    // may be out of memory, not damage; the next recorded crash reinitializes it
    test_fs_files()[CRASHLOG_FILE_PATH] = "not json";
    TEST_ASSERT_EQUAL_STRING("{\"total\":0,\"entries\":[]}", boot1::crashlog_get_json().c_str());
    TEST_ASSERT_EQUAL(1, (int)test_fs_files().count(CRASHLOG_FILE_PATH));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_normal_boot_writes_nothing);
    RUN_TEST(test_panic_with_coredump);
    RUN_TEST(test_garbage_rtc_values_logged_as_zero);
    RUN_TEST(test_brownout_recorded);
    RUN_TEST(test_rotation_drops_oldest);
    RUN_TEST(test_full_log_with_backtraces_not_wiped);
    RUN_TEST(test_corrupted_file_reinitialized);
    RUN_TEST(test_oversized_file_reinitialized);
    RUN_TEST(test_boot_refreshes_rtc_values);
    RUN_TEST(test_total_cache);
    RUN_TEST(test_total_without_file);
    RUN_TEST(test_get_json);
    return UNITY_END();
}
