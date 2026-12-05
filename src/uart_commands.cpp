// Device 1 command list, manual send and after-connect send.
// Based on PR #4 by visilya (https://github.com/zvldz/ESP32-UART-Bridge/pull/4)
#include "uart_commands.h"
#include <LittleFS.h>
#include <new>
#include <strings.h>
#include "device_stats.h"
#include "device_types.h"
#include "logging.h"
#include "protocols/protocol_types.h"
#include "uart/uart1_tx_service.h"
#include "uart/uart_interface.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

extern Config config;
extern UartInterface* uartBridgeSerial;

namespace UartCommands {

namespace {

const char* const FILE_PATH = "/uart_cmds.json";
const char* const TARGET_DEVICE1 = "device1";
const char* const HEX_PREFIX = "hex:";
const char* const BREAK_PREFIX = "break:";
constexpr uint8_t TYPE_ANY = 0xFF;

// Command types = Protocol Optimization modes, plus "any"
struct TypeName {
    const char* name;
    uint8_t type;
};
const TypeName TYPES[] = {
    {"raw", PROTOCOL_RAW},      {"mavlink", PROTOCOL_MAVLINK}, {"sbus", PROTOCOL_SBUS},
    {"crsf", PROTOCOL_CRSF},    {"terminal", PROTOCOL_TERMINAL}, {"nmea", PROTOCOL_NMEA},
    {"any", TYPE_ANY},
};

enum Kind : uint8_t {
    KIND_TEXT,    // Text, NMEA checksum fill-in, CR LF appended
    KIND_HEX,     // Bytes exactly as given
    KIND_BREAK,   // UART BREAK, then the text after "break:" as is
};

struct Command {
    char name[MAX_NAME + 1];
    char target[MAX_TARGET + 1];
    uint8_t data[MAX_CMD];   // Text characters (no terminator) or hex bytes
    uint8_t len;
    uint8_t type;
    Kind kind;
    bool afterConnect;
};

// Guarded by listMutex: replaced by the web task (import), read by the web
// task (send, list) and the loop task (after connect)
Command* list = nullptr;
size_t listCount = 0;
SemaphoreHandle_t listMutex = nullptr;

// After-connect state, loop task only
uint32_t lastRxBytes = 0;
uint32_t lastRxChangeMs = 0;
uint32_t connectedAtMs = 0;   // When data (re)appeared; 0 = nothing pending
bool sentForThisLink = false;
uint32_t lastAutoMs = 0;

bool lock() {
    if (!listMutex) listMutex = xSemaphoreCreateMutex();
    return listMutex && xSemaphoreTake(listMutex, pdMS_TO_TICKS(100)) == pdTRUE;
}
void unlock() { xSemaphoreGive(listMutex); }

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// Trimmed view of src: start pointer and length
const char* trimmed(const char* src, size_t& len) {
    while (isSpace(*src)) src++;
    len = strlen(src);
    while (len > 0 && isSpace(src[len - 1])) len--;
    return src;
}

const char* typeName(uint8_t type) {
    for (const TypeName& t : TYPES) {
        if (t.type == type) return t.name;
    }
    return "?";
}

bool parseType(const char* s, uint8_t& type) {
    for (const TypeName& t : TYPES) {
        if (strcasecmp(s, t.name) == 0) {
            type = t.type;
            return true;
        }
    }
    return false;
}

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

// "B5 62", "0xB5,0x62", "b5, 62": bytes separated by spaces and / or commas,
// one or two hex digits each, optional 0x. Returns the byte count, 0 on error
size_t parseHex(const char* s, size_t sLen, uint8_t* out, size_t outSize) {
    size_t n = 0;
    size_t i = 0;
    while (i < sLen) {
        if (isSpace(s[i]) || s[i] == ',') {
            i++;
            continue;
        }
        if (s[i] == '0' && i + 1 < sLen && (s[i + 1] == 'x' || s[i + 1] == 'X')) i += 2;
        int hi = i < sLen ? hexValue(s[i]) : -1;
        if (hi < 0) return 0;
        i++;
        int v = hi;
        if (i < sLen && hexValue(s[i]) >= 0) {
            v = (hi << 4) | hexValue(s[i]);
            i++;
        }
        if (i < sLen && !isSpace(s[i]) && s[i] != ',') return 0;  // 3+ digits or junk
        if (n >= outSize) return 0;
        out[n++] = (uint8_t)v;
    }
    return n;
}

// Command text from the file / web page into c (data, len, kind).
// Returns nullptr on success, else the reason
const char* parseCommand(const char* src, Command& c) {
    size_t len = 0;
    const char* s = trimmed(src, len);
    if (len == 0) return "no command";
    if (len >= 4 && strncasecmp(s, HEX_PREFIX, 4) == 0) {
        c.kind = KIND_HEX;
        size_t n = parseHex(s + 4, len - 4, c.data, sizeof(c.data));
        if (n == 0) return "bad hex bytes (or more than the limit)";
        c.len = (uint8_t)n;
        return nullptr;
    }
    c.kind = KIND_TEXT;
    if (len >= 6 && strncasecmp(s, BREAK_PREFIX, 6) == 0) {
        c.kind = KIND_BREAK;   // "break:" alone = BREAK only
        s += 6;
        len -= 6;
    }
    if (len > MAX_CMD) return "command too long";
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '\r' || s[i] == '\n') return "one line only";
    }
    memcpy(c.data, s, len);
    c.len = (uint8_t)len;
    return nullptr;
}

// Parse the entries into a new array. Entries beyond MAX_COMMANDS are ignored
// and names are cut to MAX_NAME; any other problem fails the whole import
// with the entry number in err (a cut command would be a different command)
bool parseList(JsonArrayConst arr, Command*& out, size_t& outCount, String& err) {
    out = nullptr;
    outCount = 0;
    size_t n = arr.size();
    if (n > MAX_COMMANDS) {
        log_msg(LOG_WARNING, "UART commands: %u entries, only the first %u are kept",
                (unsigned)n, (unsigned)MAX_COMMANDS);
        n = MAX_COMMANDS;
    }
    if (n == 0) return true;

    Command* cmds = new (std::nothrow) Command[n];
    if (!cmds) {
        err = "Out of memory";
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        JsonObjectConst e = arr[i].as<JsonObjectConst>();
        Command& c = cmds[i];
        const char* problem = nullptr;

        size_t len = 0;
        const char* s = trimmed(e["name"] | "", len);
        if (len == 0) {
            problem = "no name";
        } else {
            if (len > MAX_NAME) {
                // Cut on a UTF-8 character boundary: never before a
                // continuation byte (10xxxxxx), which would split a character
                len = MAX_NAME;
                while (len > 0 && ((uint8_t)s[len] & 0xC0) == 0x80) len--;
            }
            memcpy(c.name, s, len);
            c.name[len] = 0;
        }

        if (!problem && !parseType(e["type"] | "", c.type)) {
            problem = "type must be raw, mavlink, sbus, crsf, terminal, nmea or any";
        }

        if (!problem) {
            s = trimmed(e["target"] | TARGET_DEVICE1, len);
            if (len == 0 || len > MAX_TARGET) {
                problem = "bad target";
            } else {
                memcpy(c.target, s, len);
                c.target[len] = 0;
            }
        }

        if (!problem && !e["checksum"].isNull()) {
            problem = "\"checksum\" is not supported in this version";
        }

        if (!problem) problem = parseCommand(e["cmd"] | "", c);
        c.afterConnect = e["after_connect"] | false;

        if (problem) {
            err = "Command " + String((unsigned)(i + 1)) + ": " + problem;
            delete[] cmds;
            return false;
        }
    }
    out = cmds;
    outCount = n;
    return true;
}

// The list part of a document: {"uart_commands":[...]} or a bare array.
// Returns false if there is none
bool findList(JsonVariantConst src, JsonArrayConst& arr) {
    if (src.is<JsonArrayConst>()) {
        arr = src.as<JsonArrayConst>();
        return true;
    }
    if (src["uart_commands"].is<JsonArrayConst>()) {
        arr = src["uart_commands"].as<JsonArrayConst>();
        return true;
    }
    return false;
}

// Command back to its file form: the text, "break:..." or "hex:B5 62 ..."
String commandText(const Command& c) {
    String s;
    if (c.kind != KIND_HEX) {
        s.reserve(c.len + 6);
        if (c.kind == KIND_BREAK) s += BREAK_PREFIX;
        for (size_t i = 0; i < c.len; i++) s += (char)c.data[i];
        return s;
    }
    static const char HEX_CHARS[] = "0123456789ABCDEF";
    s.reserve(4 + c.len * 3);
    s += HEX_PREFIX;
    for (size_t i = 0; i < c.len; i++) {
        if (i) s += ' ';
        s += HEX_CHARS[c.data[i] >> 4];
        s += HEX_CHARS[c.data[i] & 0x0F];
    }
    return s;
}

void writeListJson(JsonArray out, const Command* cmds, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const Command& c = cmds[i];
        JsonObject o = out.add<JsonObject>();
        o["type"] = typeName(c.type);
        if (strcmp(c.target, TARGET_DEVICE1) != 0) o["target"] = c.target;
        o["name"] = c.name;
        o["cmd"] = commandText(c);
        if (c.afterConnect) o["after_connect"] = true;
    }
}

bool saveFile(const Command* cmds, size_t n) {
    if (n == 0) {
        if (LittleFS.exists(FILE_PATH)) LittleFS.remove(FILE_PATH);
        return true;
    }
    JsonDocument doc;
    writeListJson(doc["uart_commands"].to<JsonArray>(), cmds, n);
    String json;
    serializeJson(doc, json);
    File f = LittleFS.open(FILE_PATH, "w");
    if (!f) return false;
    size_t written = f.write((const uint8_t*)json.c_str(), json.length());
    f.close();
    if (written != json.length()) {
        LittleFS.remove(FILE_PATH);
        return false;
    }
    return true;
}

// Swap in a parsed list; the old one is freed. Caller holds the lock
void replaceList(Command* cmds, size_t n) {
    Command* old = list;
    list = cmds;
    listCount = n;
    delete[] old;
}

// Parse and install a list: replace the current one, or add it after it
bool importParsed(JsonArrayConst arr, bool append, String& err) {
    Command* cmds = nullptr;
    size_t n = 0;
    if (!parseList(arr, cmds, n, err)) return false;

    if (append && n > 0) {
        if (!lock()) {
            delete[] cmds;
            err = "Busy, try again";
            return false;
        }
        size_t total = listCount + n;
        Command* joined = total <= MAX_COMMANDS ? new (std::nothrow) Command[total] : nullptr;
        if (joined) {
            for (size_t i = 0; i < listCount; i++) joined[i] = list[i];
            for (size_t i = 0; i < n; i++) joined[listCount + i] = cmds[i];
        }
        size_t had = listCount;
        unlock();
        delete[] cmds;
        if (!joined) {
            err = total > MAX_COMMANDS
                ? "The list would have " + String((unsigned)total) + " commands, the limit is " +
                      String((unsigned)MAX_COMMANDS) + " (" + String((unsigned)had) + " already there)"
                : String("Out of memory");
            return false;
        }
        cmds = joined;
        n = total;
    }

    if (!saveFile(cmds, n)) {
        delete[] cmds;
        err = "Failed to save the command list";
        return false;
    }
    if (!lock()) {
        delete[] cmds;
        err = "Busy, try again";
        return false;
    }
    replaceList(cmds, n);
    unlock();
    log_msg(LOG_INFO, "UART commands: %s, %u in the list", append ? "added" : "imported", (unsigned)n);
    return true;
}

// Shown and sent in the current Protocol Optimization mode
bool isActive(const Command& c) {
    return strcmp(c.target, TARGET_DEVICE1) == 0 &&
           (c.type == TYPE_ANY || c.type == config.protocolOptimization);
}

// Wire bytes of a command: hex and break text as is, text formatted.
// Returns 0 on overflow (a bare break has none: check the kind)
size_t wireBytes(const Command& c, uint8_t* out, size_t outSize) {
    if (c.kind != KIND_TEXT) {
        if (c.len > outSize) return 0;
        memcpy(out, c.data, c.len);
        return c.len;
    }
    char text[MAX_CMD + 1];
    memcpy(text, c.data, c.len);
    text[c.len] = 0;
    return format(text, reinterpret_cast<char*>(out), outSize);
}

bool enqueue(const uint8_t* data, size_t len) {
    Uart1TxService* tx = Uart1TxService::getInstance();
    return tx && tx->enqueue(data, len);
}

// Out to Device 1: text and hex through the TX queue; a break straight
// through the UART driver (the byte queue cannot carry a break), so it may
// overtake bytes still queued
bool sendWire(Kind kind, const uint8_t* data, size_t len) {
    if (kind != KIND_BREAK) return len && enqueue(data, len);
    if (config.device1.role != D1_UART1 || !uartBridgeSerial) return false;
    return uartBridgeSerial->sendBreak(data, len);
}

int hexDigit(uint8_t v) { return v < 10 ? '0' + v : 'A' + v - 10; }

}  // namespace

size_t format(const char* cmd, char* out, size_t outSize) {
    size_t len = strlen(cmd);
    bool fill = len >= 2 && (cmd[0] == '$' || cmd[0] == '!') && cmd[len - 1] == '*';
    size_t total = len + (fill ? 2 : 0) + 2;
    if (total + 1 > outSize) return 0;
    memcpy(out, cmd, len);
    if (fill) {
        uint8_t cs = 0;
        for (size_t i = 1; i < len - 1; i++) cs ^= (uint8_t)cmd[i];
        out[len++] = (char)hexDigit(cs >> 4);
        out[len++] = (char)hexDigit(cs & 0x0F);
    }
    out[len++] = '\r';
    out[len++] = '\n';
    out[len] = 0;
    return len;
}

void init() {
    if (!listMutex) listMutex = xSemaphoreCreateMutex();
    if (!LittleFS.exists(FILE_PATH)) return;
    File f = LittleFS.open(FILE_PATH, "r");
    if (!f) return;
    String json = f.readString();
    f.close();

    JsonDocument doc;
    JsonArrayConst arr;
    String err;
    Command* cmds = nullptr;
    size_t n = 0;
    if (deserializeJson(doc, json) || !findList(doc.as<JsonVariantConst>(), arr) ||
        !parseList(arr, cmds, n, err)) {
        log_msg(LOG_WARNING, "UART commands: %s unreadable, ignored %s", FILE_PATH, err.c_str());
        return;
    }
    if (!lock()) {
        delete[] cmds;
        return;
    }
    replaceList(cmds, n);
    unlock();
    if (n) log_msg(LOG_INFO, "UART commands: %u loaded", (unsigned)n);
}

bool importJson(const char* json, size_t len, bool append, String& err) {
    JsonDocument doc;
    if (deserializeJson(doc, json, len)) {
        err = "Invalid JSON";
        return false;
    }
    JsonArrayConst arr;
    if (!findList(doc.as<JsonVariantConst>(), arr)) {
        err = doc["config_version"].is<int>()
            ? "This is a configuration without a command list: use Import Config"
            : "No command list (\"uart_commands\") in the file";
        return false;
    }
    return importParsed(arr, append, err);
}

bool importVariant(JsonVariantConst src, String& err) {
    if (!src["uart_commands"].is<JsonArrayConst>()) return true;
    return importParsed(src["uart_commands"].as<JsonArrayConst>(), false, err);
}

void clear() {
    if (LittleFS.exists(FILE_PATH)) LittleFS.remove(FILE_PATH);
    if (lock()) {
        replaceList(nullptr, 0);
        unlock();
    }
}

void toJson(JsonArray out) {
    if (!lock()) return;
    writeListJson(out, list, listCount);
    unlock();
}

size_t count() {
    if (!lock()) return 0;
    size_t n = listCount;
    unlock();
    return n;
}

bool sendIndex(size_t index) {
    uint8_t wire[MAX_LINE + 1];
    char name[MAX_NAME + 1];
    size_t len = 0;
    bool found = false;
    Kind kind = KIND_TEXT;
    if (!lock()) return false;
    if (index < listCount && isActive(list[index])) {
        found = true;
        kind = list[index].kind;
        len = wireBytes(list[index], wire, sizeof(wire));
        memcpy(name, list[index].name, sizeof(name));
    }
    unlock();
    if (!found || !sendWire(kind, wire, len)) return false;
    log_msg(LOG_INFO, "UART command sent: %s", name);
    return true;
}

bool sendText(const char* text) {
    Command c;
    if (parseCommand(text ? text : "", c)) return false;
    uint8_t wire[MAX_LINE + 1];
    size_t len = wireBytes(c, wire, sizeof(wire));
    return sendWire(c.kind, wire, len);
}

void process() {
    if (config.device1.role != D1_UART1) {
        connectedAtMs = 0;
        return;
    }
    uint32_t now = millis();
    uint32_t rx = g_deviceStats.device1.rxBytes.load(std::memory_order_relaxed);
    if (rx != lastRxBytes) {
        // Data after boot or after a silence: a new link
        if (lastRxChangeMs == 0 || now - lastRxChangeMs > SILENCE_GAP_MS) {
            sentForThisLink = false;
            connectedAtMs = now ? now : 1;
        }
        lastRxBytes = rx;
        lastRxChangeMs = now ? now : 1;
    }
    if (sentForThisLink || connectedAtMs == 0 || now - connectedAtMs < SETTLE_MS) return;
    sentForThisLink = true;
    connectedAtMs = 0;

    // One command at a time: format under the list lock, send outside it
    size_t sent = 0;
    size_t total = 0;
    for (size_t i = 0;; i++) {
        uint8_t wire[MAX_LINE + 1];
        size_t len = 0;
        bool more;
        bool flagged = false;
        Kind kind = KIND_TEXT;
        if (!lock()) break;
        more = i < listCount;
        if (more && list[i].afterConnect && isActive(list[i])) {
            flagged = true;
            kind = list[i].kind;
            len = wireBytes(list[i], wire, sizeof(wire));
            total++;
        }
        unlock();
        if (!more) break;
        if (flagged && sendWire(kind, wire, len)) sent++;
    }
    if (total == 0) return;
    lastAutoMs = now ? now : 1;
    log_msg(LOG_INFO, "UART commands: %u of %u after-connect command(s) sent",
            (unsigned)sent, (unsigned)total);
}

uint32_t lastAutoSendMs() { return lastAutoMs; }

}  // namespace UartCommands
