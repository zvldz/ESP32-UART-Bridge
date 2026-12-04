#include "uart1_tx_service.h"
#include "../logging.h"
#include "../device_stats.h"

Uart1TxService* Uart1TxService::getInstance() {
    // Function-local static: thread-safe in C++11+. First callers race from
    // two tasks (bridge task via pipeline createSenders, async_tcp via the
    // web terminal), so the naive lazy-new pattern could double-construct.
    static Uart1TxService instance;
    return &instance;
}

Uart1TxService::Uart1TxService() : 
    txRing(nullptr), uart(nullptr), ringMutex(nullptr),
    totalBytes(0), droppedBytes(0), writeErrors(0),
    maxWritePerCall(1024) {
}

Uart1TxService::~Uart1TxService() {
    if (txRing) {
        delete txRing;
        txRing = nullptr;
    }
    if (ringMutex) {
        vSemaphoreDelete(ringMutex);
        ringMutex = nullptr;
    }
}

bool Uart1TxService::init(UartInterface* uartInterface, size_t ringSize) {
    // Get config reference
    extern Config config;

    // Don't create TX resources for RX-only Device 1 roles: both install the
    // UART with tx buffer = 0, so a ring would never drain (availableForWrite
    // is permanently 0) - it would only waste RAM and blackhole the bytes
    if (config.device1.role == D1_SBUS_IN || config.device1.role == D1_CRSF_IN) {
        uart = uartInterface;  // Store interface but don't create ring
        log_msg(LOG_INFO, "UART1 TX service disabled for RX-only role (saving ~4KB)");
        return true;
    }

    // Normal initialization continues
    uart = uartInterface;

    // Create TX ring buffer
    txRing = new CircularBuffer();
    txRing->init(ringSize);
    log_msg(LOG_INFO, "UART1 TX ring initialized: %zu bytes", ringSize);

    // Create mutex for thread-safety
    ringMutex = xSemaphoreCreateMutex();
    if (!ringMutex) {
        log_msg(LOG_ERROR, "Failed to create UART1 TX mutex");
        return false;
    }

    log_msg(LOG_INFO, "UART1 TX service initialized: %zu byte ring", ringSize);
    return true;
}

bool Uart1TxService::enqueue(const uint8_t* data, size_t len) {
    if (!txRing || !ringMutex) return false;

    // Mutex needed: can be called from UDP callback (lwIP task on core 0).
    // Bounded wait: the bridge task holds this mutex across UART writes and
    // OTA suspends it at an arbitrary point - a portMAX_DELAY take from
    // async_tcp would then wedge the OTA upload (and the device) forever.
    if (xSemaphoreTake(ringMutex, pdMS_TO_TICKS(50)) != pdTRUE) {
        droppedBytes += len;
        return false;
    }
    
    // FIFO with eviction if full
    size_t free = txRing->freeSpace();
    if (free < len) {
        size_t toDrop = len - free;
        txRing->consume(toDrop);  // Drop oldest data
        droppedBytes += toDrop;
        log_msg(LOG_DEBUG, "UART1 TX: Dropped %zu old bytes", toDrop);
    }
    
    size_t written = txRing->write(data, len);
    
    xSemaphoreGive(ringMutex);
    
    return written == len;
}

void Uart1TxService::processTxQueue() {
    if (!txRing) return;  // Skip if no TX ring (SBUS_IN mode)
    if (!uart || !ringMutex) return;
    
    // Quick check without mutex
    if (txRing->available() == 0) return;
    if (uart->availableForWrite() == 0) return;
    
    // === DIAGNOSTIC BLOCK START ===
    // TX queue monitoring
    static uint32_t lastLog = 0;
    if (millis() - lastLog > 1000) {
        size_t available = txRing->available();
        size_t canWrite = uart->availableForWrite();
        log_msg(LOG_DEBUG, "TX Queue: ring=%zu canWrite=%zu", available, canWrite);
        lastLog = millis();
    }
    // === DIAGNOSTIC BLOCK END ===
    
    // Short mutex only for reading segments (ring can be modified by enqueue)
    xSemaphoreTake(ringMutex, portMAX_DELAY);
    
    size_t totalWritten = 0;
    while (txRing->available() > 0 && totalWritten < maxWritePerCall) {
        size_t canWrite = uart->availableForWrite();
        if (canWrite == 0) break;
        
        // Get read segments (handle wrap-around)
        auto segments = txRing->getReadSegments();
        
        // Write first segment
        bool firstComplete = (segments.first.size == 0);
        if (segments.first.size > 0) {
            size_t toWrite = min(segments.first.size,
                                min(canWrite, maxWritePerCall - totalWritten));
            size_t written = uart->write(segments.first.data, toWrite);

            if (written > 0) {
                txRing->consume(written);
                totalWritten += written;
                totalBytes += written;
                g_deviceStats.device1.txBytes.fetch_add(written, std::memory_order_relaxed);
                firstComplete = (written == segments.first.size);
            } else {
                writeErrors++;
                break;
            }
        }

        // Write second segment only after the first went out completely:
        // consume() frees ring bytes from the head, so writing segment 2 while
        // segment 1 still has an unsent tail would put bytes on the wire out of
        // order and then discard that tail. The loop re-fetches segments anyway.
        if (firstComplete && segments.second.size > 0 && totalWritten < maxWritePerCall) {
            size_t canWriteSecond = uart->availableForWrite();
            if (canWriteSecond > 0) {
                size_t toWrite = min(segments.second.size,
                                   min(canWriteSecond, maxWritePerCall - totalWritten));
                size_t written = uart->write(segments.second.data, toWrite);
                
                if (written > 0) {
                    txRing->consume(written);
                    totalWritten += written;
                    totalBytes += written;
                    g_deviceStats.device1.txBytes.fetch_add(written, std::memory_order_relaxed);
                }
            }
        }
    }
    
    xSemaphoreGive(ringMutex);
}