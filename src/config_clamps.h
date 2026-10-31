#ifndef CONFIG_CLAMPS_H
#define CONFIG_CLAMPS_H

#include "logging.h"
#include "device_types.h"  // CRSF_FILTER_ALL

// Range-clamp helpers for values loaded from JSON (file may be hand-edited
// or corrupted; the web form validates, the file path must too).
// They take the value as a wide int straight from the JSON read: the check must
// happen BEFORE the assignment into a uint8_t/uint16_t field, otherwise an
// out-of-range number (e.g. 264) is truncated first and may look valid (8).
// Header-only so the native unit tests exercise the same code as config.cpp.
// UART baudrate accepted from the web API and from the config file
#define UART_BAUDRATE_MIN 300
#define UART_BAUDRATE_MAX 5000000

inline uint8_t clamp_u8(const char* name, int v, int lo, int hi, int def) {
    if (v < lo || v > hi) {
        log_msg(LOG_WARNING, "Config: %s=%d out of range [%d..%d], using %d", name, v, lo, hi, def);
        return (uint8_t)def;
    }
    return (uint8_t)v;
}

inline int clamp_int(const char* name, int v, int lo, int hi, int def) {
    if (v < lo || v > hi) {
        log_msg(LOG_WARNING, "Config: %s=%d out of range [%d..%d], using %d", name, v, lo, hi, def);
        return def;
    }
    return v;
}

inline uint8_t clamp_crsf_filter(const char* name, int v) {
    if (v < 0 || (v & ~(int)CRSF_FILTER_ALL)) {
        log_msg(LOG_WARNING, "Config: %s=0x%02X has invalid bits, using 0x%02X", name, v, CRSF_FILTER_ALL);
        return CRSF_FILTER_ALL;
    }
    return (uint8_t)v;
}

#endif // CONFIG_CLAMPS_H
