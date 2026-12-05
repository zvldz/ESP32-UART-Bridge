// Native tests: config.cpp save/load on an in-memory LittleFS. Every setting
// the export writes must come back unchanged from the file (a field missing on
// the load side silently resets to its default after a reboot or an import),
// plus the backup/rollback and version handling of config_save/config_load.
// Built as an S3-Zero BLE build: USB Host, UART2 and Device 5 all present.
#define BLE_ENABLED
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <Preferences.h>
#include "config.h"
#include "defines.h"
#include "config.cpp"

void setUp() {
    test_fs_files().clear();
    test_fs_write_budget() = -1;
    test_nvs_storage().clear();
}
void tearDown() {}

// Every exported setting set to a valid non-default value
static void setAllNonDefault(Config* c) {
    c->baudrate = 921600;
    c->databits = UART_DATA_7_BITS;
    c->parity = UART_PARITY_EVEN;
    c->stopbits = UART_STOP_BITS_2;
    c->flowcontrol = true;
    c->uart1InvertRx = true;
    c->uart1InvertTx = true;
    c->ledSwapRG = true;
    c->gnssJammingLed = true;
    c->uartCmdsCard = true;
    c->ssid = "Bridge-AP";
    c->password = "secret123";
    c->wifi_ap_mode = WIFI_AP_ALWAYS_ON;
    c->wifi_mode = BRIDGE_WIFI_MODE_AP_STA;
    c->wifi_networks[0].ssid = "Home";
    c->wifi_networks[0].password = "pw-home";
    c->wifi_networks[0].hidden = true;
    c->wifi_networks[1].ssid = "Field";
    c->wifi_networks[1].password = "pw-field";
    c->wifi_tx_power = 60;
    c->wifi_ap_channel = 6;
    c->mdns_hostname = "my-bridge";
    c->usb_mode = USB_MODE_HOST;
    c->device1.role = D1_SBUS_IN;
    c->device2.role = D2_UART2;
    c->device2.sbusOutputFormat = SBUS_FMT_TEXT;
    c->device2.outRate = 30;
    c->device2.crsfFilter = 0x05;
    c->device3.role = D3_UART3_BRIDGE;
    c->device3.sbusOutputFormat = SBUS_FMT_TEXT;
    c->device3.outRate = 20;
    c->device3.crsfFilter = 0x0A;
    c->device4.role = D4_LOG_NETWORK;
    strcpy(c->device4_config.target_ip, "192.168.1.50");
    c->device4_config.port = 14550;
    c->device4_config.auto_broadcast = true;
    c->device4_config.sbusOutputFormat = SBUS_FMT_TEXT;
    c->device4_config.udpSourceTimeout = 2000;
    c->device4_config.udpSendRate = 25;
    c->device4_config.crsfFilter = 0x11;
    c->log_level_web = LOG_DEBUG;
    c->log_level_uart = LOG_ERROR;
    c->log_level_network = LOG_INFO;
    c->protocolOptimization = PROTOCOL_MAVLINK;
    c->udpBatchingEnabled = false;
    c->mavlinkRouting = true;
    c->nmeaUsbInputFilter = false;
    c->nmeaTcpInputFilter = false;
    c->sbusTimingKeeper = true;
    c->rcTextFormat = RC_TEXT_R2D2;
    c->device5_config.role = D5_BT_SBUS_TEXT;
    c->device5_config.btSendRate = 30;
    c->device5_config.crsfFilter = 0x21;
}

// Leaves (path=value) of an exported config
static void leaves(JsonVariantConst v, const std::string& path, std::map<std::string, std::string>& out) {
    if (v.is<JsonObjectConst>()) {
        for (JsonPairConst kv : v.as<JsonObjectConst>()) leaves(kv.value(), path + "/" + kv.key().c_str(), out);
    } else {
        std::string s;
        serializeJson(v, s);
        out[path] = s;
    }
}
static std::map<std::string, std::string> leavesOf(const String& json) {
    JsonDocument doc;
    TEST_ASSERT_FALSE(deserializeJson(doc, json.c_str()));
    std::map<std::string, std::string> out;
    leaves(doc.as<JsonVariantConst>(), "", out);
    return out;
}

// The test itself must cover every exported field: a field added to the export
// without a value here fails, so its load side gets checked too
void test_fixture_changes_every_exported_field() {
    Config def, mod;
    config_init(&def);
    config_init(&mod);
    setAllNonDefault(&mod);
    auto a = leavesOf(config_to_json(&def));
    auto b = leavesOf(config_to_json(&mod));
    TEST_ASSERT_EQUAL(a.size(), b.size());
    for (auto& kv : a) {
        if (kv.first == "/config_version") continue;
        TEST_ASSERT_TRUE_MESSAGE(b.count(kv.first), kv.first.c_str());
        TEST_ASSERT_NOT_EQUAL_MESSAGE(0, kv.second.compare(b[kv.first]), (kv.first + " not changed by the fixture").c_str());
    }
}

// Export -> import gives the same config, field by field
void test_import_restores_every_field() {
    Config src, dst;
    config_init(&src);
    setAllNonDefault(&src);
    String json = config_to_json(&src);
    config_init(&dst);
    TEST_ASSERT_TRUE(config_load_from_json(&dst, json));
    auto a = leavesOf(json);
    auto b = leavesOf(config_to_json(&dst));
    for (auto& kv : a) {
        TEST_ASSERT_EQUAL_STRING_MESSAGE(kv.second.c_str(), b[kv.first].c_str(), kv.first.c_str());
    }
}

// Same through the file: save, then a "reboot" loads it back
void test_save_then_load_restores_every_field() {
    Config src, dst;
    config_init(&src);
    setAllNonDefault(&src);
    TEST_ASSERT_TRUE(config_save(&src));
    config_init(&dst);
    config_load(&dst);
    TEST_ASSERT_EQUAL_STRING(config_to_json(&src).c_str(), config_to_json(&dst).c_str());
    // Device 5 role mirrored to NVS for the early BT/BLE decision
    Preferences prefs;
    prefs.begin("btconfig", true);
    TEST_ASSERT_EQUAL(D5_BT_SBUS_TEXT, prefs.getUChar("d5_role", 0));
}

// First boot: no file - defaults are written
void test_first_boot_writes_defaults() {
    Config c;
    config_init(&c);
    config_load(&c);
    TEST_ASSERT_EQUAL(1, (int)test_fs_files().count("/config.json"));
    TEST_ASSERT_EQUAL(D2_USB, c.device2.role);
}

// A save keeps the previous file as backup.json
void test_save_keeps_backup() {
    Config c;
    config_init(&c);
    config_save(&c);
    String first = config_to_json(&c);
    c.baudrate = 57600;
    TEST_ASSERT_TRUE(config_save(&c));
    TEST_ASSERT_EQUAL_STRING(first.c_str(), test_fs_files()["/backup.json"].c_str());
}

// A short write (flash full) fails the save and puts the previous file back
void test_short_write_rolls_back() {
    Config c;
    config_init(&c);
    c.baudrate = 57600;
    config_save(&c);
    std::string good = test_fs_files()["/config.json"];

    c.baudrate = 9600;
    test_fs_write_budget() = 20;
    TEST_ASSERT_FALSE(config_save(&c));
    test_fs_write_budget() = -1;
    TEST_ASSERT_EQUAL_STRING(good.c_str(), test_fs_files()["/config.json"].c_str());

    Config loaded;
    config_init(&loaded);
    config_load(&loaded);
    TEST_ASSERT_EQUAL(57600, (int)loaded.baudrate);
}

// Power loss between "config -> backup" and the new write: only backup.json
// is left, and it is used instead of falling back to defaults
void test_missing_config_restored_from_backup() {
    Config c;
    config_init(&c);
    c.baudrate = 230400;
    test_fs_files()["/backup.json"] = config_to_json(&c);
    Config loaded;
    config_init(&loaded);
    config_load(&loaded);
    TEST_ASSERT_EQUAL(230400, (int)loaded.baudrate);
    TEST_ASSERT_EQUAL(1, (int)test_fs_files().count("/config.json"));
}

// A corrupt config.json is retried once from the backup
void test_corrupt_config_falls_back_to_backup() {
    Config c;
    config_init(&c);
    c.baudrate = 460800;
    test_fs_files()["/backup.json"] = config_to_json(&c);
    test_fs_files()["/config.json"] = "{\"uart\":{\"baud";
    Config loaded;
    config_init(&loaded);
    config_load(&loaded);
    TEST_ASSERT_EQUAL(460800, (int)loaded.baudrate);
}

// A v9 file (single client network) is migrated and saved once as v10
void test_v9_config_migrated_and_saved() {
    test_fs_files()["/config.json"] =
        "{\"config_version\":9,\"wifi\":{\"ssid\":\"AP\",\"password\":\"12345678\",\"mode\":1,"
        "\"client_ssid\":\"Home\",\"client_password\":\"pw\"}}";
    Config c;
    config_init(&c);
    config_load(&c);
    TEST_ASSERT_EQUAL_STRING("Home", c.wifi_networks[0].ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("pw", c.wifi_networks[0].password.c_str());
    TEST_ASSERT_EQUAL(BRIDGE_WIFI_MODE_CLIENT, c.wifi_mode);

    JsonDocument doc;
    TEST_ASSERT_FALSE(deserializeJson(doc, test_fs_files()["/config.json"]));
    TEST_ASSERT_EQUAL(CURRENT_CONFIG_VERSION, doc["config_version"].as<int>());
    TEST_ASSERT_EQUAL_STRING("Home", doc["wifi"]["networks"][0]["ssid"]);
}

// A file from a newer firmware is used but not rewritten (keys this firmware
// does not know survive a downgrade)
void test_newer_config_not_rewritten() {
    std::string newer = "{\"config_version\":99,\"uart\":{\"baudrate\":38400},\"future\":{\"x\":1}}";
    test_fs_files()["/config.json"] = newer;
    Config c;
    config_init(&c);
    config_load(&c);
    TEST_ASSERT_EQUAL(38400, (int)c.baudrate);
    TEST_ASSERT_EQUAL_STRING(newer.c_str(), test_fs_files()["/config.json"].c_str());
}

// Hostile values: out-of-range numbers and an invalid hostname fall back to defaults
void test_import_rejects_invalid_values() {
    Config c;
    config_init(&c);
    TEST_ASSERT_TRUE(config_load_from_json(&c,
        "{\"config_version\":10,\"wifi\":{\"tx_power\":264,\"ap_channel\":99,\"mdns_hostname\":\"bad name!\"},"
        "\"devices\":{\"device2\":42,\"device2_crsf_filter\":255},\"logging\":{\"web\":7},"
        "\"protocol\":{\"rc_text_format\":9}}"));
    TEST_ASSERT_EQUAL(RC_TEXT_ESP_BRIDGE, c.rcTextFormat);
    TEST_ASSERT_EQUAL(DEFAULT_WIFI_TX_POWER, c.wifi_tx_power);
    TEST_ASSERT_EQUAL(1, c.wifi_ap_channel);
    TEST_ASSERT_EQUAL_STRING("", c.mdns_hostname.c_str());
    TEST_ASSERT_EQUAL(D2_USB, c.device2.role);
    TEST_ASSERT_EQUAL(CRSF_FILTER_ALL, c.device2.crsfFilter);
    TEST_ASSERT_EQUAL(LOG_WARNING, c.log_level_web);
}

// Only a configuration export imports as a config: any other JSON would load
// as all defaults, i.e. a factory reset
void test_import_check_accepts_only_config_exports() {
    Config c;
    config_init(&c);
    TEST_ASSERT_NULL(config_import_check(config_to_json(&c)));
    TEST_ASSERT_NULL(config_import_check(R"({"config_version":9,"wifi":{"ssid":"x"}})"));
    TEST_ASSERT_NOT_NULL(config_import_check("not json"));
    TEST_ASSERT_NOT_NULL(config_import_check("{}"));
    TEST_ASSERT_NOT_NULL(config_import_check(R"({"uart":{"baudrate":115200}})"));   // no version
    TEST_ASSERT_NOT_NULL(config_import_check(R"({"config_version":10})"));          // no settings
    const char* why = config_import_check(R"({"uart_commands":[{"type":"any","name":"A","cmd":"A"}]})");
    TEST_ASSERT_NOT_NULL(why);
    TEST_ASSERT_TRUE(strstr(why, "Import Commands") != nullptr);
    TEST_ASSERT_TRUE(strstr(config_import_check(R"([{"type":"any"}])"), "Import Commands") != nullptr);
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_fixture_changes_every_exported_field);
    RUN_TEST(test_import_restores_every_field);
    RUN_TEST(test_save_then_load_restores_every_field);
    RUN_TEST(test_first_boot_writes_defaults);
    RUN_TEST(test_save_keeps_backup);
    RUN_TEST(test_short_write_rolls_back);
    RUN_TEST(test_missing_config_restored_from_backup);
    RUN_TEST(test_corrupt_config_falls_back_to_backup);
    RUN_TEST(test_v9_config_migrated_and_saved);
    RUN_TEST(test_newer_config_not_rewritten);
    RUN_TEST(test_import_rejects_invalid_values);
    RUN_TEST(test_import_check_accepts_only_config_exports);
    return UNITY_END();
}
