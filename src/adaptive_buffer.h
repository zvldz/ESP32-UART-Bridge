#ifndef ADAPTIVE_BUFFER_H
#define ADAPTIVE_BUFFER_H

#include "types.h"
#include "circular_buffer.h"
#include "logging.h"
#include <Arduino.h>

// Calculate adaptive buffer size based on baud rate
static inline size_t calculateAdaptiveBufferSize(uint32_t baudrate) {
    // Fixed at 2048 — adaptive sizing (256-2048) caused issues with MAVLink bursts
    return 2048;
    // Previous adaptive sizing (disabled):
    // if (baudrate >= 921600) return 2048;
    // if (baudrate >= 460800) return 1024;
    // if (baudrate >= 230400) return 768;
    // if (baudrate >= 115200) return 384;
    // return 256;
}

// Initialize adaptive buffer timing
// Timing pointers reference uartBridgeTask stack variables installed by
// initBridgeContext — never allocated here, never freed
static inline void initAdaptiveBuffer(BridgeContext* ctx, size_t size) {
    // Set buffer size
    ctx->adaptive.bufferSize = size;

    *ctx->adaptive.bufferStartTime = micros();
    *ctx->adaptive.lastByteTime = micros();

    log_msg(LOG_INFO, "Adaptive buffer timing initialized for %zu bytes", size);
}

#endif // ADAPTIVE_BUFFER_H
