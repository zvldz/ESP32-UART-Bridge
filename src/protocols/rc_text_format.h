// RC channel text formats for the SBUS and CRSF text outputs
//   ESP-Bridge: "RC 1500,1500,...,1500\r\n"  - 16 channels in microseconds
//   R2D2:       "$0,0,...,0,\r\n"            - 24 fields of EdgeTX raw values
//               (raw = (us - 1500) * 2, -1024..+1024 at 100 %), trailing comma after
//               the last field, as the EdgeTX R2D2 USB-VCP LUA script sends them.
//               Fields 17-24 are 0: SBUS / CRSF carry 16 channels
#pragma once

#include <stdint.h>
#include <stddef.h>

enum RcTextFormat : uint8_t {
    RC_TEXT_ESP_BRIDGE = 0,
    RC_TEXT_R2D2 = 1
};
static constexpr uint8_t RC_TEXT_FORMAT_MAX = RC_TEXT_R2D2;

static constexpr int RC_TEXT_CHANNELS = 16;
static constexpr int R2D2_FIELDS = 24;

// Longest line of either format + null, with every field at its widest int:
// R2D2 "$" + 24 * ("-NNNNNNNNNN" + ",") + "\r\n" + null = 1 + 24 * 12 + 2 + 1 = 292
static constexpr size_t RC_TEXT_BUFFER_SIZE = 292;

// Appends the decimal value at pos (no snprintf: CRSF formats every RC frame, up to
// 500 Hz). Returns the new pos; the caller's buffer must hold 11 more chars
inline size_t rcTextAppendInt(char* buffer, size_t pos, int value) {
    unsigned int mag = (value < 0) ? 0u - (unsigned int)value : (unsigned int)value;
    if (value < 0) buffer[pos++] = '-';
    char digits[10];
    int n = 0;
    do {
        digits[n++] = (char)('0' + mag % 10);
        mag /= 10;
    } while (mag);
    while (n) buffer[pos++] = digits[--n];
    return pos;
}

// Format 16 channels (microseconds) as one null-terminated text line of the given
// format. Returns the line length (without the null), 0 if the buffer is too small
inline size_t formatRcText(const int* us, uint8_t format, char* buffer, size_t bufferSize) {
    if (bufferSize < RC_TEXT_BUFFER_SIZE) return 0;
    size_t pos = 0;

    if (format == RC_TEXT_R2D2) {
        buffer[pos++] = '$';
        for (int i = 0; i < R2D2_FIELDS; i++) {
            pos = rcTextAppendInt(buffer, pos, (i < RC_TEXT_CHANNELS) ? (us[i] - 1500) * 2 : 0);
            buffer[pos++] = ',';
        }
    } else {
        buffer[pos++] = 'R';
        buffer[pos++] = 'C';
        buffer[pos++] = ' ';
        for (int i = 0; i < RC_TEXT_CHANNELS; i++) {
            if (i) buffer[pos++] = ',';
            pos = rcTextAppendInt(buffer, pos, us[i]);
        }
    }

    buffer[pos++] = '\r';
    buffer[pos++] = '\n';
    buffer[pos] = '\0';
    return pos;
}
