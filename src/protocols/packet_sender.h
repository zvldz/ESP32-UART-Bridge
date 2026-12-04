#ifndef PACKET_SENDER_H
#define PACKET_SENDER_H

#include "protocol_types.h"
#include "../types.h"
#include "../logging.h"
#include "sbus_text.h"
#include "rate_limit.h"
#ifdef SBUS_MAVLINK_SUPPORT
#include "sbus_mavlink.h"
#endif
#include <deque>
#include <Arduino.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

// PacketSender buffer size constants
static constexpr size_t DEFAULT_MAX_PACKETS = 20;
static constexpr size_t DEFAULT_MAX_BYTES = 8192;
static constexpr size_t USB_MAX_PACKETS = 128; 
static constexpr size_t USB_MAX_BYTES = 24576;
// UDP: the bridge task distributes a whole parsed UART chunk at once (dozens of
// packets during a MAVLink param download), so the queue must hold a burst
static constexpr size_t UDP_MAX_PACKETS = 128;
static constexpr size_t UDP_MAX_BYTES = 16384;

// Low-memory guard in enqueue(): below LOW_HEAP_FREE the largest free block is
// checked; a packet is dropped when it is under LOW_HEAP_BLOCK (room for a deque
// node plus the packet copy with margin)
static constexpr size_t LOW_HEAP_FREE = 8192;
static constexpr size_t LOW_HEAP_BLOCK = 2048;

// Queued packet with send progress tracking
struct QueuedPacket {
    ParsedPacket packet;
    size_t sendOffset;      // Partial send progress (UART, BLE; UDP/USB send whole packets)
    uint32_t enqueueTime;   // When packet was queued
    
    QueuedPacket() : sendOffset(0), enqueueTime(0) {}
    explicit QueuedPacket(const ParsedPacket& p) : packet(p), sendOffset(0) {
        enqueueTime = micros();
    }
};

class PacketSender {
protected:
    // Single FIFO queue. Shared between the bridge task (enqueue) and
    // senderTask (processSendQueue) - ALL structural access goes under
    // queueMutex. Lock-free reads of plain counters (stats getters) are
    // tolerated: they may return stale values but cannot fault.
    std::deque<QueuedPacket> packetQueue;
    SemaphoreHandle_t queueMutex;

    // RAII guard for queueMutex; check locked() before touching the queue
    class QueueLock {
        SemaphoreHandle_t mtx = nullptr;
    public:
        QueueLock(SemaphoreHandle_t m, TickType_t timeout) {
            if (m && xSemaphoreTake(m, timeout) == pdTRUE) mtx = m;
        }
        ~QueueLock() { if (mtx) xSemaphoreGive(mtx); }
        bool locked() const { return mtx != nullptr; }
    };

    // Queue limits
    size_t maxQueuePackets;    // Max number of packets
    size_t maxQueueBytes;      // Max total bytes in queue
    size_t currentQueueBytes;  // Current total bytes

    // Statistics
    uint32_t totalSent;
    uint32_t totalDropped;
    uint32_t maxQueueDepth;    // Max queue depth seen

    // SBUS output format (for SBUS_OUT roles)
    // 0 = BINARY, 1 = TEXT, 2 = MAVLINK (see SbusOutputFormat enum)
    uint8_t sbusOutputFormat = 0;
    
public:
    PacketSender(size_t maxPackets = DEFAULT_MAX_PACKETS, size_t maxBytes = DEFAULT_MAX_BYTES) :
        maxQueuePackets(maxPackets),
        maxQueueBytes(maxBytes),
        currentQueueBytes(0),
        totalSent(0),
        totalDropped(0),
        maxQueueDepth(0) {
        queueMutex = xSemaphoreCreateMutex();
    }

    virtual ~PacketSender() {
        // Clean queue - CRITICAL: free all packets
        {
            QueueLock lock(queueMutex, portMAX_DELAY);
            while (!packetQueue.empty()) {
                packetQueue.front().packet.free();
                packetQueue.pop_front();
            }
            currentQueueBytes = 0;
        }
        if (queueMutex) vSemaphoreDelete(queueMutex);
    }
    
    // Check if sender will accept packet
    bool willAccept(size_t size) const {
        return packetQueue.size() < maxQueuePackets && 
               currentQueueBytes + size <= maxQueueBytes;
    }
    
    // Add packet to queue
    virtual bool enqueue(const ParsedPacket& packet) {
        // Short timeout: on contention drop the packet rather than stall
        // the bridge task behind a slow sender
        QueueLock lock(queueMutex, pdMS_TO_TICKS(5));
        if (!lock.locked()) {
            totalDropped++;
            return false;
        }

        // Check if we can accept; evict oldest packets until the new one
        // actually fits (one small drop does not make room for a large
        // packet - enqueueing anyway would let the queue settle above
        // maxQueueBytes and spill pool exhaustion into heap allocations)
        // A packet that cannot fit even into an empty queue is rejected up front,
        // instead of emptying the queue first for nothing
        if (packet.size > maxQueueBytes) {
            totalDropped++;
            return false;
        }
        while (!willAccept(packet.size)) {
            if (!dropOldestPacket()) {
                totalDropped++;
                return false;
            }
        }

        // The deque grows in ~512 B node blocks through plain operator new,
        // which aborts on failure (no exceptions). Drop the packet while the
        // heap is nearly exhausted instead of letting push_back reboot the
        // board. Free size is a cheap counter; the largest-block walk runs
        // only when the heap is already low.
        if (heap_caps_get_free_size(MALLOC_CAP_DEFAULT) < LOW_HEAP_FREE &&
            heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT) < LOW_HEAP_BLOCK) {
            totalDropped++;
            static uint32_t lastLowHeapLog = 0;
            uint32_t now = millis();
            if (now - lastLowHeapLog >= 1000) {
                log_msg(LOG_WARNING, "%s: low memory, packet dropped", getName());
                lastLowHeapLog = now;
            }
            return false;
        }

        ParsedPacket finalCopy = packet.duplicate();

        if (!finalCopy.data) {
            log_msg(LOG_ERROR, "%s: Failed to duplicate packet", getName());
            totalDropped++;
            return false;
        }

        // Enqueue
        QueuedPacket qp(finalCopy);
        packetQueue.push_back(qp);
        currentQueueBytes += finalCopy.size;
        
        // Update max depth
        if (packetQueue.size() > maxQueueDepth) {
            maxQueueDepth = packetQueue.size();
        }
        
        return true;
    }
    
    // Direct send without queue (for fast path protocols like SBUS)
    // Returns number of bytes sent (may be 0 on error)
    virtual size_t sendDirect(const uint8_t* data, size_t size) = 0;

    // Process queue and send packets (MUST handle partial send!)
    // @param bulkMode - true if parser detected bulk transfer
    virtual void processSendQueue(bool bulkMode = false) = 0;

    // Check if device is ready
    virtual bool isReady() const = 0;

    // Get device name for logging
    virtual const char* getName() const = 0;
    
    // Get statistics
    uint32_t getSentCount() const { return totalSent; }
    uint32_t getDroppedCount() const { return totalDropped; }
    size_t getQueueDepth() const { return packetQueue.size(); }
    size_t getQueueBytes() const { return currentQueueBytes; }
    size_t getMaxQueueDepth() const { return maxQueueDepth; }

    // SBUS output format configuration
    void setSbusOutputFormat(uint8_t format) { sbusOutputFormat = format; }
    uint8_t getSbusOutputFormat() const { return sbusOutputFormat; }
    
    
    void getDetailedStats(char* buffer, size_t bufSize) {
        snprintf(buffer, bufSize,
                "%s: Sent=%u Dropped=%u Queue=%zu/%zu bytes=%zu/%zu",
                getName(), totalSent, totalDropped,
                packetQueue.size(), maxQueuePackets,
                currentQueueBytes, maxQueueBytes);
    }
    
protected:
    // Drop oldest packet if queue full. Caller must hold queueMutex.
    bool dropOldestPacket() {
        if (!packetQueue.empty()) {
            ParsedPacket& pkt = packetQueue.front().packet;

            // Safety check: skip already-freed packets (corruption recovery)
            if (pkt.data == nullptr && pkt.allocSize == 0) {
                packetQueue.pop_front();
                totalDropped++;
                return true;
            }

            currentQueueBytes -= pkt.size;
            pkt.free();
            packetQueue.pop_front();
            totalDropped++;
            return true;
        }
        return false;
    }
};

#endif // PACKET_SENDER_H