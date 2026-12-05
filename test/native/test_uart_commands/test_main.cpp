// Native tests: UartCommands - file format (type / target / name / cmd /
// after_connect, text and hex commands), limits and errors, NMEA checksum
// fill-in, sending through Uart1TxService (wire bytes checked), visibility by
// Protocol Optimization mode, after-connect timing, import / export / clear.
#include "../stubs/stubs.cpp"

#include <unity.h>
#include <string>
#include <vector>
#include <LittleFS.h>
#include "device_types.h"
#include "device_stats.h"
#include "protocols/protocol_types.h"
#include "uart/uart1_tx_service.h"
#include "../../../src/uart/uart1_tx_service.cpp"
#include "uart_commands.h"
#include "../../../src/uart_commands.cpp"

Config config;
DeviceStatistics g_deviceStats;

// UART mock: everything written goes to `wire`
class MockUart : public UartInterface {
public:
    std::string wire;
    int availableForWrite() override { return 4096; }
    size_t write(const uint8_t* buf, size_t size) override {
        wire.append(reinterpret_cast<const char*>(buf), size);
        return size;
    }
    size_t write(uint8_t b) override { return write(&b, 1); }
    void begin(const UartConfig&, int8_t, int8_t) override {}
    int available() override { return 0; }
    int read() override { return -1; }
    void flush() override {}
    void end() override {}
    void setRxBufferSize(size_t) override {}
    bool sendBreak(const uint8_t* after, size_t len) override {
        wire += "<BRK>";
        wire.append(reinterpret_cast<const char*>(after), len);
        return true;
    }
};

static MockUart uart;
UartInterface* uartBridgeSerial = &uart;   // main.cpp global in the firmware

// Everything sent since the last call
static std::string drainWire() {
    Uart1TxService::getInstance()->processTxQueue();
    std::string w = uart.wire;
    uart.wire.clear();
    return w;
}

static bool import(const std::string& json, String* errOut = nullptr) {
    String err;
    bool ok = UartCommands::importJson(json.c_str(), json.size(), false, err);
    if (errOut) *errOut = err;
    return ok;
}

static std::string exported() {
    JsonDocument doc;
    UartCommands::toJson(doc["uart_commands"].to<JsonArray>());
    std::string s;
    serializeJson(doc, s);
    return s;
}

void setUp() {
    static bool txReady = false;
    if (!txReady) {
        TEST_ASSERT_TRUE(Uart1TxService::getInstance()->init(&uart, 1024));
        txReady = true;
    }
    test_fs_files().clear();
    UartCommands::clear();
    drainWire();
    config.device1.role = D1_UART1;
    config.protocolOptimization = PROTOCOL_NMEA;
    g_deviceStats.device1.rxBytes.store(0);
    test_set_millis(1000);
}
void tearDown() {}

void test_format_fills_nmea_checksum() {
    char out[64];
    size_t n = UartCommands::format("$PQTMSAVEPAR*", out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("$PQTMSAVEPAR*5A\r\n", out);
    TEST_ASSERT_EQUAL(17, n);
    UartCommands::format("$PQTMSAVEPAR*5A", out, sizeof(out));   // checksum given: kept
    TEST_ASSERT_EQUAL_STRING("$PQTMSAVEPAR*5A\r\n", out);
    UartCommands::format("ATI", out, sizeof(out));               // other text: as is
    TEST_ASSERT_EQUAL_STRING("ATI\r\n", out);
    UartCommands::format("!AIQ*", out, sizeof(out));             // '!' start too
    TEST_ASSERT_EQUAL('*', out[4]);
    TEST_ASSERT_EQUAL(0, UartCommands::format("$PQTMSAVEPAR*", out, 10));  // does not fit
}

void test_import_send_text_and_hex() {
    TEST_ASSERT_TRUE(import(R"({"uart_commands":[
        {"type":"nmea","name":"Save","cmd":"$PQTMSAVEPAR*"},
        {"type":"nmea","name":"UBX","cmd":"hex:B5 62,0x06 0x09"}]})"));
    TEST_ASSERT_EQUAL(2, UartCommands::count());
    TEST_ASSERT_TRUE(UartCommands::sendIndex(0));
    TEST_ASSERT_EQUAL_STRING("$PQTMSAVEPAR*5A\r\n", drainWire().c_str());
    TEST_ASSERT_TRUE(UartCommands::sendIndex(1));
    std::string w = drainWire();
    TEST_ASSERT_EQUAL(4, w.size());                               // hex: no CR LF
    TEST_ASSERT_EQUAL_HEX8(0xB5, (uint8_t)w[0]);
    TEST_ASSERT_EQUAL_HEX8(0x62, (uint8_t)w[1]);
    TEST_ASSERT_EQUAL_HEX8(0x06, (uint8_t)w[2]);
    TEST_ASSERT_EQUAL_HEX8(0x09, (uint8_t)w[3]);
    TEST_ASSERT_FALSE(UartCommands::sendIndex(2));                // no such command
}

void test_bare_array_accepted() {
    TEST_ASSERT_TRUE(import(R"([{"type":"any","name":"Ping","cmd":"PING"}])"));
    TEST_ASSERT_EQUAL(1, UartCommands::count());
}

void test_export_round_trip() {
    std::string in = R"({"uart_commands":[{"type":"nmea","name":"Save","cmd":"$PQTMSAVEPAR*"},)"
                     R"({"type":"terminal","target":"device3","name":"Modem","cmd":"ATZ","after_connect":true},)"
                     R"({"type":"any","name":"Bin","cmd":"hex:b5 62 0x1"}]})";
    TEST_ASSERT_TRUE(import(in));
    std::string out = exported();
    TEST_ASSERT_EQUAL_STRING(
        R"({"uart_commands":[{"type":"nmea","name":"Save","cmd":"$PQTMSAVEPAR*"},)"
        R"({"type":"terminal","target":"device3","name":"Modem","cmd":"ATZ","after_connect":true},)"
        R"({"type":"any","name":"Bin","cmd":"hex:B5 62 01"}]})",
        out.c_str());
    // The exported form imports back to the same list
    TEST_ASSERT_TRUE(import(out));
    TEST_ASSERT_EQUAL_STRING(out.c_str(), exported().c_str());
}

void test_list_survives_reboot() {
    TEST_ASSERT_TRUE(import(R"([{"type":"nmea","name":"Save","cmd":"$PQTMSAVEPAR*"}])"));
    std::string before = exported();
    // "Reboot": drop the live list without touching the file, load it again
    UartCommands::replaceList(nullptr, 0);
    TEST_ASSERT_EQUAL(0, UartCommands::count());
    UartCommands::init();
    TEST_ASSERT_EQUAL_STRING(before.c_str(), exported().c_str());
}

void test_errors_keep_the_old_list() {
    TEST_ASSERT_TRUE(import(R"([{"type":"nmea","name":"Save","cmd":"$PQTMSAVEPAR*"}])"));
    std::string before = exported();
    String err;
    const char* bad[] = {
        "not json",
        R"({"other":1})",
        R"([{"name":"A","cmd":"X"}])",                                  // no type
        R"([{"type":"modbus","name":"A","cmd":"X"}])",                  // unknown type
        R"([{"type":"nmea","cmd":"X"}])",                               // no name
        R"([{"type":"nmea","name":"A"}])",                              // no command
        R"([{"type":"nmea","name":"A","cmd":"hex:B5 6Z"}])",            // bad hex digit
        R"([{"type":"nmea","name":"A","cmd":"hex:B56"}])",              // 3 digits
        R"([{"type":"nmea","name":"A","cmd":"hex:"}])",                 // no bytes
        R"([{"type":"nmea","name":"A","cmd":"X","checksum":"ubx"}])",   // not supported yet
        R"([{"type":"nmea","name":"A","cmd":"X","target":"a_very_long_target"}])",
    };
    for (const char* json : bad) {
        TEST_ASSERT_FALSE_MESSAGE(import(json, &err), json);
        TEST_ASSERT_TRUE_MESSAGE(err.length() > 0, json);
    }
    TEST_ASSERT_EQUAL_STRING(before.c_str(), exported().c_str());
    TEST_ASSERT_TRUE(import(R"([{"type":"nmea","name":"A","cmd":"X","checksum":"ubx"}])", &err) == false);
    TEST_ASSERT_TRUE(strstr(err.c_str(), "Command 1") != nullptr);
}

void test_limits() {
    // Name cut, command over the limit refused, entries over the limit dropped
    std::string longName(40, 'N');
    TEST_ASSERT_TRUE(import("[{\"type\":\"any\",\"name\":\"" + longName + "\",\"cmd\":\"X\"}]"));
    TEST_ASSERT_TRUE(exported().find(std::string(UartCommands::MAX_NAME, 'N') + "\"") != std::string::npos);
    TEST_ASSERT_TRUE(exported().find(std::string(UartCommands::MAX_NAME + 1, 'N')) == std::string::npos);

    std::string longCmd(UartCommands::MAX_CMD + 1, 'C');
    TEST_ASSERT_FALSE(import("[{\"type\":\"any\",\"name\":\"A\",\"cmd\":\"" + longCmd + "\"}]"));
    std::string maxCmd(UartCommands::MAX_CMD, 'C');
    TEST_ASSERT_TRUE(import("[{\"type\":\"any\",\"name\":\"A\",\"cmd\":\"" + maxCmd + "\"}]"));
    TEST_ASSERT_TRUE(UartCommands::sendIndex(0));
    TEST_ASSERT_EQUAL(UartCommands::MAX_CMD + 2, drainWire().size());

    std::string many = "[";
    for (int i = 0; i < 20; i++) {
        if (i) many += ",";
        many += "{\"type\":\"any\",\"name\":\"C" + std::to_string(i) + "\",\"cmd\":\"X\"}";
    }
    many += "]";
    TEST_ASSERT_TRUE(import(many));
    TEST_ASSERT_EQUAL(UartCommands::MAX_COMMANDS, UartCommands::count());
}

void test_type_and_target_decide_what_is_sent() {
    TEST_ASSERT_TRUE(import(R"([
        {"type":"nmea","name":"N","cmd":"NMEA"},
        {"type":"terminal","name":"T","cmd":"TERM"},
        {"type":"any","name":"A","cmd":"ANY"},
        {"type":"nmea","target":"device3","name":"D3","cmd":"D3"}])"));
    config.protocolOptimization = PROTOCOL_NMEA;
    TEST_ASSERT_TRUE(UartCommands::sendIndex(0));
    TEST_ASSERT_FALSE(UartCommands::sendIndex(1));    // terminal command in NMEA mode
    TEST_ASSERT_TRUE(UartCommands::sendIndex(2));     // any
    TEST_ASSERT_FALSE(UartCommands::sendIndex(3));    // other target: kept, not sent
    TEST_ASSERT_EQUAL_STRING("NMEA\r\nANY\r\n", drainWire().c_str());
    config.protocolOptimization = PROTOCOL_TERMINAL;
    TEST_ASSERT_FALSE(UartCommands::sendIndex(0));
    TEST_ASSERT_TRUE(UartCommands::sendIndex(1));
    TEST_ASSERT_EQUAL_STRING("TERM\r\n", drainWire().c_str());
}

void test_send_text() {
    TEST_ASSERT_TRUE(UartCommands::sendText("  $PQTMVERNO*  "));
    char expect[32];
    UartCommands::format("$PQTMVERNO*", expect, sizeof(expect));
    TEST_ASSERT_EQUAL_STRING(expect, drainWire().c_str());
    TEST_ASSERT_TRUE(UartCommands::sendText("hex:01 02"));
    TEST_ASSERT_EQUAL(2, drainWire().size());
    TEST_ASSERT_FALSE(UartCommands::sendText(""));
    TEST_ASSERT_FALSE(UartCommands::sendText("hex:zz"));
    TEST_ASSERT_FALSE(UartCommands::sendText(std::string(UartCommands::MAX_CMD + 1, 'x').c_str()));
}

// Device 1 data arrives at `ms`, then the loop runs until `until`
static void dataAt(uint32_t ms) {
    test_set_millis(ms);
    g_deviceStats.device1.rxBytes.fetch_add(10);
    UartCommands::process();
}

static void loopTo(uint32_t ms) {
    test_set_millis(ms);
    UartCommands::process();
}

void test_after_connect_order_timing_and_relink() {
    TEST_ASSERT_TRUE(import(R"([
        {"type":"nmea","name":"Manual","cmd":"MANUAL"},
        {"type":"nmea","name":"First","cmd":"FIRST","after_connect":true},
        {"type":"terminal","name":"Other mode","cmd":"OTHER","after_connect":true},
        {"type":"any","name":"Second","cmd":"hex:41 42","after_connect":true}])"));

    dataAt(5000);                     // first data after boot
    loopTo(5900);
    TEST_ASSERT_EQUAL(0, drainWire().size());          // waits SETTLE_MS
    dataAt(5950);                     // steady stream: not a new link
    loopTo(6000);
    TEST_ASSERT_EQUAL_STRING("FIRST\r\nAB", drainWire().c_str());  // list order, mode filter
    TEST_ASSERT_EQUAL(6000, UartCommands::lastAutoSendMs());

    dataAt(6500);                     // data keeps coming: sent once per link
    loopTo(8000);
    TEST_ASSERT_EQUAL(0, drainWire().size());

    dataAt(11000);                    // after > SILENCE_GAP_MS: device reconnected
    loopTo(12000);
    TEST_ASSERT_EQUAL_STRING("FIRST\r\nAB", drainWire().c_str());
}

void test_after_connect_only_for_uart_bridge() {
    TEST_ASSERT_TRUE(import(R"([{"type":"any","name":"A","cmd":"A","after_connect":true}])"));
    config.device1.role = D1_SBUS_IN;
    dataAt(5000);
    loopTo(7000);
    TEST_ASSERT_EQUAL(0, drainWire().size());
}

void test_clear_removes_file_and_list() {
    TEST_ASSERT_TRUE(import(R"([{"type":"any","name":"A","cmd":"A"}])"));
    TEST_ASSERT_TRUE(LittleFS.exists("/uart_cmds.json"));
    UartCommands::clear();
    TEST_ASSERT_EQUAL(0, UartCommands::count());
    TEST_ASSERT_FALSE(LittleFS.exists("/uart_cmds.json"));
    // An empty import also clears
    TEST_ASSERT_TRUE(import(R"([{"type":"any","name":"A","cmd":"A"}])"));
    TEST_ASSERT_TRUE(import(R"({"uart_commands":[]})"));
    TEST_ASSERT_EQUAL(0, UartCommands::count());
    TEST_ASSERT_FALSE(LittleFS.exists("/uart_cmds.json"));
}

void test_full_config_import_without_list_keeps_it() {
    TEST_ASSERT_TRUE(import(R"([{"type":"any","name":"A","cmd":"A"}])"));
    JsonDocument doc;
    deserializeJson(doc, R"({"uart":{"baudrate":115200}})");
    String err;
    TEST_ASSERT_TRUE(UartCommands::importVariant(doc.as<JsonVariantConst>(), err));
    TEST_ASSERT_EQUAL(1, UartCommands::count());
    deserializeJson(doc, R"({"uart":{},"uart_commands":[{"type":"nmea","name":"B","cmd":"B"},{"type":"nmea","name":"C","cmd":"C"}]})");
    TEST_ASSERT_TRUE(UartCommands::importVariant(doc.as<JsonVariantConst>(), err));
    TEST_ASSERT_EQUAL(2, UartCommands::count());
}

void test_break_command() {
    TEST_ASSERT_TRUE(import(R"([
        {"type":"terminal","name":"SysRq reboot","cmd":"break:b"},
        {"type":"terminal","name":"Break only","cmd":"break:"}])"));
    config.protocolOptimization = PROTOCOL_TERMINAL;
    TEST_ASSERT_TRUE(UartCommands::sendIndex(0));
    TEST_ASSERT_TRUE(UartCommands::sendIndex(1));
    TEST_ASSERT_EQUAL_STRING("<BRK>b<BRK>", drainWire().c_str());
    TEST_ASSERT_TRUE(exported().find(R"("cmd":"break:b")") != std::string::npos);
    TEST_ASSERT_TRUE(UartCommands::sendText("break:s"));
    TEST_ASSERT_EQUAL_STRING("<BRK>s", drainWire().c_str());
    config.device1.role = D1_SBUS_IN;                  // Device 1 is not a UART bridge
    TEST_ASSERT_FALSE(UartCommands::sendIndex(0));
}

// The example files in examples/uart_commands load as they are
void test_example_files_import() {
    const char* files[] = {
        "examples/uart_commands/quectel_lg290p.json",
        "examples/uart_commands/ublox_m8.json",
        "examples/uart_commands/linux_serial_console.json",
    };
    for (const char* path : files) {
        FILE* f = fopen(path, "rb");
        TEST_ASSERT_NOT_NULL_MESSAGE(f, path);
        std::string json;
        char buf[512];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) json.append(buf, n);
        fclose(f);
        String err;
        TEST_ASSERT_TRUE_MESSAGE(import(json, &err), (std::string(path) + ": " + err.c_str()).c_str());
        TEST_ASSERT_TRUE(UartCommands::count() > 0);
    }
}

static bool append(const std::string& json, String* errOut = nullptr) {
    String err;
    bool ok = UartCommands::importJson(json.c_str(), json.size(), true, err);
    if (errOut) *errOut = err;
    return ok;
}

void test_append_adds_after_existing() {
    TEST_ASSERT_TRUE(import(R"([{"type":"any","name":"A","cmd":"A"}])"));
    TEST_ASSERT_TRUE(append(R"([{"type":"any","name":"B","cmd":"B"},{"type":"any","name":"C","cmd":"C"}])"));
    TEST_ASSERT_EQUAL(3, UartCommands::count());
    TEST_ASSERT_TRUE(exported().find(R"("name":"A")") < exported().find(R"("name":"C")"));
    // Too many in total: refused whole, the list unchanged
    std::string many = "[";
    for (int i = 0; i < 14; i++) {
        if (i) many += ",";
        many += "{\"type\":\"any\",\"name\":\"X\",\"cmd\":\"X\"}";
    }
    many += "]";
    String err;
    TEST_ASSERT_FALSE(append(many, &err));
    TEST_ASSERT_TRUE(strstr(err.c_str(), "limit") != nullptr);
    TEST_ASSERT_EQUAL(3, UartCommands::count());
    // Saved: survives a reboot
    UartCommands::replaceList(nullptr, 0);
    UartCommands::init();
    TEST_ASSERT_EQUAL(3, UartCommands::count());
    // Append to an empty list = import
    UartCommands::clear();
    TEST_ASSERT_TRUE(append(R"([{"type":"any","name":"D","cmd":"D"}])"));
    TEST_ASSERT_EQUAL(1, UartCommands::count());
}

void test_config_file_refused_with_hint() {
    TEST_ASSERT_TRUE(import(R"([{"type":"any","name":"A","cmd":"A"}])"));
    String err;
    TEST_ASSERT_FALSE(import(R"({"config_version":10,"uart":{"baudrate":115200}})", &err));
    TEST_ASSERT_TRUE(strstr(err.c_str(), "Import Config") != nullptr);
    TEST_ASSERT_EQUAL(1, UartCommands::count());
}

// Names are UTF-8 and cut to MAX_NAME bytes only on a character boundary
void test_utf8_names_cut_on_character_boundary() {
    std::string zhe = "\xD0\x96";                    // Cyrillic letter, 2 bytes
    std::string rocket = "\xF0\x9F\x9A\x80";         // Emoji, 4 bytes
    std::string cyr, emo = "A";
    for (int i = 0; i < 20; i++) cyr += zhe;         // 40 bytes
    for (int i = 0; i < 10; i++) emo += rocket;      // 41 bytes
    TEST_ASSERT_TRUE(import("[{\"type\":\"any\",\"name\":\"" + cyr + "\",\"cmd\":\"X\"},"
                            "{\"type\":\"any\",\"name\":\"" + emo + "\",\"cmd\":\"Y\"}]"));
    std::string out = exported();
    std::string cyrCut, emoCut = "A";
    for (int i = 0; i < 16; i++) cyrCut += zhe;      // 32 bytes: fits exactly
    for (int i = 0; i < 7; i++) emoCut += rocket;    // 29 bytes: the 8th emoji would split
    TEST_ASSERT_TRUE(out.find("\"name\":\"" + cyrCut + "\"") != std::string::npos);
    TEST_ASSERT_TRUE(out.find("\"name\":\"" + emoCut + "\"") != std::string::npos);
    // The cut names import back unchanged (valid UTF-8)
    TEST_ASSERT_TRUE(import(out));
    TEST_ASSERT_EQUAL_STRING(out.c_str(), exported().c_str());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_format_fills_nmea_checksum);
    RUN_TEST(test_import_send_text_and_hex);
    RUN_TEST(test_bare_array_accepted);
    RUN_TEST(test_export_round_trip);
    RUN_TEST(test_list_survives_reboot);
    RUN_TEST(test_errors_keep_the_old_list);
    RUN_TEST(test_limits);
    RUN_TEST(test_type_and_target_decide_what_is_sent);
    RUN_TEST(test_send_text);
    RUN_TEST(test_after_connect_order_timing_and_relink);
    RUN_TEST(test_after_connect_only_for_uart_bridge);
    RUN_TEST(test_clear_removes_file_and_list);
    RUN_TEST(test_full_config_import_without_list_keeps_it);
    RUN_TEST(test_break_command);
    RUN_TEST(test_example_files_import);
    RUN_TEST(test_append_adds_after_existing);
    RUN_TEST(test_config_file_refused_with_hint);
    RUN_TEST(test_utf8_names_cut_on_character_boundary);
    return UNITY_END();
}
