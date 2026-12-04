#include "buffer_manager.h"
#include "../logging.h"
#include "../adaptive_buffer.h"
#include "../defines.h"
#include "../bluetooth/bluetooth_spp.h"  // self-guarded by MINIKIT_BT_ENABLED
#include "../bluetooth/bluetooth_ble.h"  // self-guarded by BLE_ENABLED
#include <atomic>

// Other tasks (log flush, BT/UDP receive callbacks) treat a non-null buffer
// pointer as "ready to write". Initialize the buffer fully first, then publish
// the pointer - a pointer seen before init() leads to a write into an
// unallocated buffer
static void publishBuffer(CircularBuffer*& slot, size_t size, bool useSlowMemory = false) {
    CircularBuffer* buf = new CircularBuffer();
    buf->init(size, useSlowMemory);
    std::atomic_thread_fence(std::memory_order_release);
    slot = buf;
}

void initProtocolBuffers(BridgeContext* ctx, Config* config) {
    // UART1 input buffer - always needed for Device1 data (UART or SBUS)
    size_t size;
    if (config->device1.role == D1_SBUS_IN) {
        size = 512;  // Fixed size for SBUS frames
        log_msg(LOG_INFO, "Device1 SBUS_IN: 512B buffer");
    } else {
        size = calculateAdaptiveBufferSize(config->baudrate);
        log_msg(LOG_INFO, "Device1 UART1: %zu bytes buffer", size);
    }
    publishBuffer(ctx->buffers.uart1InputBuffer, size);
    
    // Log buffer - only for Logger mode
    if (config->device4.role == D4_LOG_NETWORK) {
        publishBuffer(ctx->buffers.logBuffer, 1024, true);  // true = use PSRAM if available
        log_msg(LOG_INFO, "Log buffer allocated: 1024 bytes (PSRAM preferred)");
    } else {
        ctx->buffers.logBuffer = nullptr;
    }
    
    // Input buffers for bidirectional pipeline

    // USB input buffer
    if (config->device2.role == D2_USB) {  // CRSF Bridge is output-only, nothing reads input
        size_t inputBufferSize = INPUT_BUFFER_SIZE;  // Board-dependent, see defines.h
        publishBuffer(ctx->buffers.usbInputBuffer, inputBufferSize);
        log_msg(LOG_INFO, "USB input buffer allocated: %zu bytes", inputBufferSize);
    } else {
        ctx->buffers.usbInputBuffer = nullptr;
    }
    
    // UART2 input buffer
    if (config->device2.role == D2_UART2 || config->device2.role == D2_SBUS_IN || config->device2.role == D2_SBUS_OUT) {
        size_t bufferSize;
        if (config->device2.role == D2_SBUS_IN || config->device2.role == D2_SBUS_OUT) {
            bufferSize = 256;  // Physical SBUS
        } else {
            bufferSize = 4096;  // UART2
        }
        publishBuffer(ctx->buffers.uart2InputBuffer, bufferSize);
        log_msg(LOG_INFO, "UART2 buffer allocated: %zu bytes", bufferSize);
    } else {
        ctx->buffers.uart2InputBuffer = nullptr;
    }
    
    // UART3 input buffer
    if (config->device3.role == D3_UART3_BRIDGE || config->device3.role == D3_SBUS_IN) {  // CRSF Bridge: output only
        size_t bufferSize;
        if (config->device3.role == D3_SBUS_IN) {
            bufferSize = 256;  // Physical SBUS
        } else {
            bufferSize = 4096;  // UART3
        }
        publishBuffer(ctx->buffers.uart3InputBuffer, bufferSize);
        log_msg(LOG_INFO, "UART3 buffer allocated: %zu bytes", bufferSize);
    } else {
        ctx->buffers.uart3InputBuffer = nullptr;
    }
    
    // UDP input buffer
    if (config->device4.role == D4_NETWORK_BRIDGE || config->device4.role == D4_NMEA_TCP ||
        config->device4.role == D4_SBUS_UDP_TX || config->device4.role == D4_SBUS_UDP_RX) {
        size_t bufferSize;
        if (config->device4.role == D4_SBUS_UDP_TX || config->device4.role == D4_SBUS_UDP_RX) {
            bufferSize = 1024;  // Network SBUS
        } else {
            bufferSize = 4096;  // Network Bridge (MAVLink/RAW), NMEA TCP client data
        }
        publishBuffer(ctx->buffers.udpInputBuffer, bufferSize);
        log_msg(LOG_INFO, "UDP input buffer allocated: %zu bytes", bufferSize);
    } else {
        ctx->buffers.udpInputBuffer = nullptr;
    }

#if defined(MINIKIT_BT_ENABLED) || defined(BLE_ENABLED)
    // Bluetooth input buffer (Classic SPP on MiniKit, BLE/NimBLE on both chips),
    // under the project-wide Device 5 guard: the SPP_Input and BLE_Input flows
    // both read it
    if (config->device5_config.role == D5_BT_BRIDGE) {
        publishBuffer(ctx->buffers.btInputBuffer, 2048);  // Small buffer: BT inflow is modest, keeps MiniKit heap happy
        log_msg(LOG_INFO, "BT input buffer allocated: 2048 bytes");
    } else {
        ctx->buffers.btInputBuffer = nullptr;
    }
#endif
}

void freeProtocolBuffers(BridgeContext* ctx) {
    if (ctx->buffers.uart1InputBuffer) {
        delete ctx->buffers.uart1InputBuffer;
        ctx->buffers.uart1InputBuffer = nullptr;
    }
    if (ctx->buffers.logBuffer) {
        delete ctx->buffers.logBuffer;
        ctx->buffers.logBuffer = nullptr;
    }
    
    // Free input buffers
    if (ctx->buffers.usbInputBuffer) {
        delete ctx->buffers.usbInputBuffer;
        ctx->buffers.usbInputBuffer = nullptr;
    }
    if (ctx->buffers.uart2InputBuffer) {
        delete ctx->buffers.uart2InputBuffer;
        ctx->buffers.uart2InputBuffer = nullptr;
    }
    if (ctx->buffers.uart3InputBuffer) {
        delete ctx->buffers.uart3InputBuffer;
        ctx->buffers.uart3InputBuffer = nullptr;
    }
    if (ctx->buffers.udpInputBuffer) {
        delete ctx->buffers.udpInputBuffer;
        ctx->buffers.udpInputBuffer = nullptr;
    }
#if defined(MINIKIT_BT_ENABLED) || defined(BLE_ENABLED)
    if (ctx->buffers.btInputBuffer) {
        // Detach from the BT module first: its RX callback runs in another task
        // and must not keep writing into freed memory (path unreachable today,
        // armed by any future bridge-restart feature)
#if defined(MINIKIT_BT_ENABLED)
        if (bluetoothSPP) bluetoothSPP->setInputBuffer(nullptr);
#endif
#if defined(BLE_ENABLED)
        if (bluetoothBLE) bluetoothBLE->setInputBuffer(nullptr);
#endif
        delete ctx->buffers.btInputBuffer;
        ctx->buffers.btInputBuffer = nullptr;
    }
#endif
}