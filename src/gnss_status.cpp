#include "gnss_status.h"
#include <Arduino.h>
#include <string.h>
#include "leds.h"

namespace {

constexpr char kJamPrefix[] = "$PQTMJAMMINGSTATUS,";
constexpr size_t kMaxLine = 48;  // "$PQTMJAMMINGSTATUS,1,3*XX" fits easily

char line[kMaxLine];
size_t lineLen = 0;
bool capturing = false;

volatile int8_t jamStatus = -1;
volatile uint32_t jamUpdatedMs = 0;

int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

// line = "$PQTMJAMMINGSTATUS,<MsgVer>,<Status>*CS" (without CR/LF)
void parseJamLine() {
    const char* star = (const char*)memchr(line, '*', lineLen);
    if (!star || (size_t)(star - line) + 3 > lineLen) return;

    uint8_t cs = 0;
    for (const char* p = line + 1; p < star; p++) cs ^= (uint8_t)*p;
    int hi = hexVal(star[1]), lo = hexVal(star[2]);
    if (hi < 0 || lo < 0 || cs != (uint8_t)((hi << 4) | lo)) return;

    // Fields after the prefix: <MsgVer>,<Status>
    const char* p = line + sizeof(kJamPrefix) - 1;
    const char* comma = (const char*)memchr(p, ',', star - p);
    if (!comma || comma + 1 >= star) return;
    int status = atoi(comma + 1);
    if (status < 0 || status > 3) return;

    jamStatus = (int8_t)status;
    jamUpdatedMs = millis();
    led_set_jamming_status((uint8_t)status);
}

}  // namespace

void gnssStatusFeed(const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        char c = (char)data[i];
        if (c == '$') {  // start of a sentence: restart capture
            capturing = true;
            lineLen = 0;
        }
        if (!capturing) continue;

        if (c == '\r' || c == '\n') {
            capturing = false;
            if (lineLen >= sizeof(kJamPrefix) - 1 &&
                memcmp(line, kJamPrefix, sizeof(kJamPrefix) - 1) == 0) {
                parseJamLine();
            }
            continue;
        }
        if (lineLen >= kMaxLine) {  // too long for the sentence we look for
            capturing = false;
            continue;
        }
        line[lineLen++] = c;
        // Early reject: not our sentence, stop copying until the next '$'
        if (lineLen <= sizeof(kJamPrefix) - 1 && c != kJamPrefix[lineLen - 1]) {
            capturing = false;
        }
    }
}

int gnssJammingStatus() {
    int status = jamStatus;
    if (status < 0) return -1;
    if (millis() - jamUpdatedMs > GNSS_JAM_STATUS_TIMEOUT_MS) return -1;
    return status;
}
