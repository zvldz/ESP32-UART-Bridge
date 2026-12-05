// SBUS Text Format Conversion
// Converts binary SBUS frames to an RC text line (RC override for Mission Planner,
// RC-Connector, ...) in the ESP-Bridge or R2D2 format, see rc_text_format.h
#pragma once

#include <stdint.h>
#include <stddef.h>
#include "sbus_common.h"
#include "rc_text_format.h"

// Text output buffer size: fits the longest line of either format
static constexpr size_t SBUS_TEXT_BUFFER_SIZE = RC_TEXT_BUFFER_SIZE;

// Convert SBUS raw value to microseconds
// OpenTX/EdgeTX standard: 172 → 988µs, 992 → 1500µs, 1811 → 2012µs
// Digital channels (CH17/CH18) are handled specially
inline int sbusToUs(int raw) {
    // Digital CH17/CH18 (flags) - high value means ON
    if (raw > 10000) return 2012;  // was 2000 in Betaflight-style
    if (raw == 0) return 988;      // was 1000 in Betaflight-style

    // OpenTX/EdgeTX compatible conversion (matches radio display)
    // 172 → 988µs, 992 → 1500µs, 1811 → 2012µs
    return 988 + (int)((raw - 172) * 1024.0f / (1811 - 172) + 0.5f);

    // Old Betaflight-style formula (1000-2000µs range):
    // return 1000 + (int)((raw - 173) * 1000.0f / (1811 - 173));
}

// Convert binary SBUS frame to a text line of the given format (RcTextFormat)
// Returns length of text string (excluding null terminator)
// buffer must be at least SBUS_TEXT_BUFFER_SIZE bytes
inline size_t sbusFrameToText(const uint8_t* frame, uint8_t format, char* buffer, size_t bufferSize) {
    if (bufferSize < SBUS_TEXT_BUFFER_SIZE || frame[0] != SBUS_START_BYTE) {
        return 0;
    }

    // Decode channels using sbus_common.h function
    uint16_t channels[SBUS_CHANNELS];
    unpackSbusChannels(frame + 1, channels);  // Skip start byte

    int us[RC_TEXT_CHANNELS];
    for (int i = 0; i < RC_TEXT_CHANNELS; i++) us[i] = sbusToUs(channels[i]);

    return formatRcText(us, format, buffer, bufferSize);
}
