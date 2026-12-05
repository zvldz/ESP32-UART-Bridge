#ifndef UDP_SENDER_H
#define UDP_SENDER_H

#include "packet_sender.h"
#include "sbus_router.h"
#include "protocol_types.h"
#include "sbus_mavlink.h"
#include "../device_types.h"
#include <ArduinoJson.h>
#include <AsyncUDP.h>
#include "../types.h"
#include "../wifi/wifi_manager.h"

class UdpSender : public PacketSender {
private:

    // Direct UDP transport
    AsyncUDP* udpTransport;  // Passed from outside

    // Multiple target IPs support (manual or auto-broadcast from scheduler)
    static constexpr size_t MAX_UDP_TARGETS = 4;
    IPAddress targetIPs[MAX_UDP_TARGETS];
    uint8_t targetCount = 0;

    // Batch buffer constants
    // Datagram payload cap for batching: 1200 B is the safe size for UDP under
    // any tunnel (WireGuard, OpenVPN, IPSec, PPPoE; RFC 8085). Larger datagrams
    // fragment there, and one lost fragment drops every frame batched into it
    static constexpr size_t MTU_SIZE = 1200;
    static constexpr size_t MAX_BATCH_PACKETS = 10;

    // Atomic packet batch state (for packets with keepWhole=true)
    // Used for: MAVLink telemetry, line-based logs, other atomic packets
    uint8_t atomicBatchBuffer[MTU_SIZE];
    size_t atomicBatchSize = 0;
    size_t atomicBatchPackets = 0;
    uint32_t atomicBatchStartMs = 0;

    // RAW batch state
    uint8_t rawBatchBuffer[MTU_SIZE];
    size_t rawBatchSize = 0;
    uint32_t lastBatchTime;
    uint32_t lastStatsLog;   // For periodic statistics logging

    // Bulk mode tracking
    bool lastBulkMode = false;

    // Batching control from config (for legacy GCS compatibility)
    bool enableAtomicBatching = true;  // Set via setBatchingEnabled()
    
    // === DIAGNOSTIC START ===
    struct {
        uint32_t totalBatches = 0;
        uint32_t atomicPacketsInBatches = 0;
        uint32_t maxPacketsInBatch = 0;
        uint32_t bulkModeBatches = 0;
        uint32_t normalModeBatches = 0;
        uint32_t lastLogMs = 0;
    } batchDiag;
    // === DIAGNOSTIC END ===

    // Batching thresholds for MAVLink/Logs (slow path)
    static constexpr size_t ATOMIC_BATCH_PACKETS_NORMAL = 2;
    static constexpr size_t ATOMIC_BATCH_PACKETS_BULK = 5;
    static constexpr size_t ATOMIC_BATCH_BYTES_NORMAL = 600;
    static constexpr size_t ATOMIC_BATCH_BYTES_BULK = 1200;
    static constexpr uint32_t ATOMIC_BATCH_TIMEOUT_MS_NORMAL = 5;
    static constexpr uint32_t ATOMIC_BATCH_TIMEOUT_MS_BULK = 20;
    static constexpr uint32_t RAW_BATCH_TIMEOUT_MS = 5;

    // Batching thresholds for SBUS (fast path via sendDirect). Batching applies
    // only at the native SBUS frame rate (send rate unlimited or >= ~70 Hz);
    // rate-limited frames are already spaced out and go out one per datagram
    static constexpr size_t SBUS_BATCH_FRAMES = 3;
    static constexpr uint32_t SBUS_BATCH_STALE_MS = 50;  // Gap since the LAST frame
    bool sbusBatchActive = false;     // Atomic batch currently holds SBUS frames
    uint32_t sbusLastFrameMs = 0;     // Arrival of the newest frame in the batch

    // Rate limiting for SBUS output (configurable via Web UI)
    // Only active for SBUS Output roles (D4_SBUS_UDP_TX, D4_SBUS_MULTICAST)
    uint32_t sendRateIntervalMs = 0;  // 0 = disabled (no rate limit)
    uint32_t nextRateSendMs = 0;  // Rate limiter schedule (rateLimitAllow)

    // Packets whose datagram was not sent. Written without the queue lock by the
    // task that sends; folded into totalDropped only under the lock
    uint32_t pendingSendFailures = 0;

    void foldSendFailures() {
        totalDropped += pendingSendFailures;
        pendingSendFailures = 0;
    }

    // Send one packet as one datagram and count the outcome
    void sendCounted(const uint8_t* data, size_t size) {
        if (sendUdpDatagram(data, size)) {
            totalSent++;
        } else {
            pendingSendFailures++;
        }
    }

    void flushBatch() {
        if (atomicBatchSize > 0) {
            // === DIAGNOSTIC START ===
            batchDiag.totalBatches++;
            batchDiag.atomicPacketsInBatches += atomicBatchPackets;
            if (atomicBatchPackets > batchDiag.maxPacketsInBatch) {
                batchDiag.maxPacketsInBatch = atomicBatchPackets;
            }
            if (lastBulkMode) {
                batchDiag.bulkModeBatches++;
            } else {
                batchDiag.normalModeBatches++;
            }

            // === DIAGNOSTIC END ===

            if (sendUdpDatagram(atomicBatchBuffer, atomicBatchSize)) {
                totalSent += atomicBatchPackets;  // Count packets sent
            } else {
                pendingSendFailures += atomicBatchPackets;
            }

            // Reset batch
            atomicBatchSize = 0;
            atomicBatchPackets = 0;
            atomicBatchStartMs = 0;
            sbusBatchActive = false;
        }
    }
    
    void flushRawBatch() {
        if (rawBatchSize > 0) {
            // === DIAGNOSTIC START ===
            log_msg(LOG_DEBUG, "[UDP-DIAG] Flush RAW batch: %zu bytes", rawBatchSize);
            // === DIAGNOSTIC END ===
            
            // RAW: one chunk = one "packet"
            sendCounted(rawBatchBuffer, rawBatchSize);
            rawBatchSize = 0;
        }
    }
    
    void flushAllBatches() {
        flushBatch();
        flushRawBatch();
    }
    
    void processAtomicPacket(QueuedPacket* item, bool bulkMode, uint32_t now) {
        // Check if batching is enabled (configurable via setBatchingEnabled)
        if (!enableAtomicBatching) {
            // Legacy mode - one packet per datagram
            flushBatch();
            sendCounted(item->packet.data, item->packet.size);
            return;
        }

        // Check if packet fits in current batch
        if (atomicBatchSize + item->packet.size > MTU_SIZE) {
            flushBatch();
        }
        
        // Add to batch
        memcpy(atomicBatchBuffer + atomicBatchSize, 
               item->packet.data, item->packet.size);
        atomicBatchSize += item->packet.size;
        atomicBatchPackets++;
        
        // Initialize batch window
        if (atomicBatchStartMs == 0) {
            atomicBatchStartMs = now;
        }
        
        // Decide if should flush
        bool shouldFlush = false;
        
        if (bulkMode) {
            // Bulk mode - optimize for throughput
            if (atomicBatchPackets >= ATOMIC_BATCH_PACKETS_BULK ||
                atomicBatchSize >= ATOMIC_BATCH_BYTES_BULK ||
                (now - atomicBatchStartMs) >= ATOMIC_BATCH_TIMEOUT_MS_BULK) {
                shouldFlush = true;
            }
        } else {
            // Normal mode - optimize for latency
            if (atomicBatchPackets >= ATOMIC_BATCH_PACKETS_NORMAL ||
                atomicBatchSize >= ATOMIC_BATCH_BYTES_NORMAL ||
                (now - atomicBatchStartMs) >= ATOMIC_BATCH_TIMEOUT_MS_NORMAL) {
                shouldFlush = true;
            }
        }
        
        if (shouldFlush) {
            flushBatch();
        }
    }
    
    void processRawPacket(QueuedPacket* item, bool bulkMode, uint32_t now) {
        if (rawBatchSize + item->packet.size > MTU_SIZE) {
            flushRawBatch();
        }
        
        if (item->packet.size <= MTU_SIZE) {
            memcpy(rawBatchBuffer + rawBatchSize, 
                   item->packet.data, item->packet.size);
            rawBatchSize += item->packet.size;
            lastBatchTime = now;
        } else {
            // Single packet too big - send alone
            flushRawBatch();
            sendCounted(item->packet.data, item->packet.size);
        }
    }
    
    void checkBatchTimeouts(bool bulkMode, uint32_t now) {
        // Check atomic packet batch timeout. An SBUS batch is managed by
        // sendDirect itself: the MAVLink 5 ms timeout would flush it after
        // every frame and defeat SBUS batching whenever the sender task runs
        if (atomicBatchSize > 0 && !sbusBatchActive) {
            uint32_t timeout = bulkMode ? ATOMIC_BATCH_TIMEOUT_MS_BULK : ATOMIC_BATCH_TIMEOUT_MS_NORMAL;
            if ((now - atomicBatchStartMs) >= timeout) {
                flushBatch();
            }
        }
        
        // Check RAW batch timeout
        if (rawBatchSize > 0) {
            if ((now - lastBatchTime) >= RAW_BATCH_TIMEOUT_MS) {
                flushRawBatch();
            }
        }
    }
    
public:
    // Direct send without queue (bypasses enqueue/processBatch path)
    size_t sendDirect(const uint8_t* data, size_t size) override {
        if (!udpTransport || !wifiIsReady()) return 0;

        // A sender fed through sendDirect may get no queue processing (SBUS), so
        // failures from previous frames are folded here too - under the lock,
        // since a CRSF sender is also processed by the sender task
        {
            QueueLock lock(queueMutex, 0);
            if (lock.locked()) foldSendFailures();
        }

        // Rate limiting (SBUS output roles only, disabled for CRSF)
        if (!rateLimitAllow(nextRateSendMs, sendRateIntervalMs, millis())) {
            return 0;
        }

        // Generic path: send immediately (CRSF text, future binary streams, etc.)
        if (!(size == SBUS_FRAME_SIZE && data[0] == SBUS_START_BYTE)) {
            sendCounted(data, size);
            return size;
        }

        // --- SBUS-specific path: format conversion + batching ---
        // The atomicBatch* / sbusBatch* state is used here on the bridge task
        // WITHOUT a lock. That is safe only because processSendQueue() never
        // runs for a sender fed this way (ProtocolPipeline::processSenders skips
        // D4_SBUS_UDP_TX). A role that feeds SBUS frames here AND gets queue
        // processing needs that skip or a lock around this state
        const uint8_t* sendData = data;
        size_t sendSize = size;

        if (sbusOutputFormat == SBUS_FMT_TEXT) {
            char* buf = SbusRouter::getInstance()->getConvertBuffer();
            if (!buf) return 0;
            sendSize = sbusFrameToText(data, SbusRouter::getInstance()->getRcTextFormat(),
                                       buf, SBUS_OUTPUT_BUFFER_SIZE);
            if (sendSize == 0) return 0;
            sendData = (const uint8_t*)buf;
        }
#ifdef SBUS_MAVLINK_SUPPORT
        else if (sbusOutputFormat == SBUS_FMT_MAVLINK) {
            char* buf = SbusRouter::getInstance()->getConvertBuffer();
            if (!buf) return 0;
            sendSize = sbusFrameToMavlink(data, (uint8_t*)buf, SBUS_OUTPUT_BUFFER_SIZE);
            if (sendSize == 0) return 0;
            sendData = (const uint8_t*)buf;
        }
#endif

        uint32_t now = millis();

        // Rate-limited output (below the native SBUS frame rate): frames are
        // already spaced by the rate, so batching would only add latency and
        // let the batch go stale before it fills - send each frame at once
        if (sendRateIntervalMs > SBUS_UPDATE_RATE_MS) {
            sendCounted(sendData, sendSize);
            return size;
        }

        // Native rate: batch SBUS_BATCH_FRAMES frames per datagram. A batch with
        // no new frame for SBUS_BATCH_STALE_MS (source gap) is discarded - SBUS
        // is state-based, old positions are worthless once newer ones exist
        if (sbusBatchActive && atomicBatchSize > 0 &&
            (now - sbusLastFrameMs) >= SBUS_BATCH_STALE_MS) {
            log_msg(LOG_WARNING, "[SBUS-UDP] Discarded stale batch: %zu frames, %zu bytes, gap %lums",
                atomicBatchPackets, atomicBatchSize, (now - sbusLastFrameMs));
            atomicBatchSize = 0;
            atomicBatchPackets = 0;
            atomicBatchStartMs = 0;
            sbusBatchActive = false;
        }

        // Check if batch buffer overflows
        if (atomicBatchSize + sendSize > MTU_SIZE) {
            // Flush current batch (incomplete - MTU overflow)
            flushBatch();
        }

        // Add to batch
        memcpy(atomicBatchBuffer + atomicBatchSize, sendData, sendSize);
        atomicBatchSize += sendSize;
        atomicBatchPackets++;
        sbusBatchActive = true;
        sbusLastFrameMs = now;

        if (atomicBatchStartMs == 0) {
            atomicBatchStartMs = now;
        }

        // Flush if reached SBUS batch threshold
        if (atomicBatchPackets >= SBUS_BATCH_FRAMES) {
            flushBatch();
        }

        return size;  // Return original size (for caller)
    }

    // Configuration method
    void setBatchingEnabled(bool enabled) {
        enableAtomicBatching = enabled;
        log_msg(LOG_INFO, "UDP batching %s", enabled ? "enabled" : "disabled");
    }

    // Set send rate in Hz (10-70). 0 = disabled (no rate limit)
    void setSendRate(uint8_t rateHz) {
        if (rateHz == 0) {
            sendRateIntervalMs = 0;  // Disabled
            log_msg(LOG_INFO, "UDP send rate: unlimited");
        } else {
            sendRateIntervalMs = 1000 / rateHz;
            log_msg(LOG_INFO, "UDP send rate: %d Hz (%lu ms interval)", rateHz, sendRateIntervalMs);
        }
    }

    // Parse comma-separated IP list into targetIPs array
    void parseTargetIPs(const char* ipList) {
        targetCount = 0;
        if (!ipList || ipList[0] == '\0') return;

        char buffer[96];
        strncpy(buffer, ipList, sizeof(buffer) - 1);
        buffer[sizeof(buffer) - 1] = '\0';

        char* token = strtok(buffer, ",");
        while (token && targetCount < MAX_UDP_TARGETS) {
            // Skip leading spaces
            while (*token == ' ') token++;
            // Remove trailing spaces
            char* end = token + strlen(token) - 1;
            while (end > token && *end == ' ') *end-- = '\0';

            if (strlen(token) > 0) {
                if (targetIPs[targetCount].fromString(token)) {
                    log_msg(LOG_DEBUG, "UDP target[%d]: %s", targetCount, token);
                    targetCount++;
                }
            }
            token = strtok(nullptr, ",");
        }
    }

    explicit UdpSender(AsyncUDP* udp) :
        PacketSender(UDP_MAX_PACKETS, UDP_MAX_BYTES),
        udpTransport(udp),
        rawBatchSize(0),
        lastBatchTime(0),
        lastStatsLog(0) {

        extern Config config;
        if (config.device4_config.auto_broadcast) {
            // Scheduler will set broadcast IP, no need to parse manual targets
            log_msg(LOG_INFO, "UdpSender: auto-broadcast mode");
        } else {
            parseTargetIPs(config.device4_config.target_ip);
            log_msg(LOG_INFO, "UdpSender: %d target(s)", targetCount);
        }
    }

    // Set broadcast IP directly (called by scheduler for auto-broadcast mode)
    void setBroadcastIP(const IPAddress& ip) {
        targetIPs[0] = ip;
        targetCount = 1;
    }

    // Reload targets from config (called by scheduler when IP changes)
    void reloadTargets() {
        extern Config config;
        parseTargetIPs(config.device4_config.target_ip);
        log_msg(LOG_DEBUG, "UDP targets reloaded: %d", targetCount);
    }
    
    ~UdpSender() {
        // Flush any pending batches before destruction
        flushAllBatches();
    }
    
    void processSendQueue(bool bulkMode = false) override {
        // Queue is shared with the bridge task (enqueue). The lock is held only
        // to take packets out: UDP writes (AsyncUDP::writeTo) wait for the tcpip
        // thread, and holding the lock across them makes enqueue time out and drop
        {
            QueueLock lock(queueMutex, pdMS_TO_TICKS(5));
            if (!lock.locked()) return;  // Try again next cycle

            foldSendFailures();

            // Check WiFi readiness for data transmission (works for both Client and AP modes)
            if (!wifiIsReady()) {
                // Clear queue silently (not counted as drops)
                while (!packetQueue.empty()) {
                    currentQueueBytes -= packetQueue.front().packet.size;
                    packetQueue.front().packet.free();
                    packetQueue.pop_front();
                }

                // Reset batch buffers for slow path only (MAVLink/Log)
                // NOTE: Do NOT reset atomicBatchPackets here - it's used by sendDirect() fast path.
                // This runs on the sender task; it never meets the SBUS fast path
                // only because processSenders() skips SBUS UDP senders (see sendDirect)
                atomicBatchSize = 0;
                rawBatchSize = 0;
                atomicBatchStartMs = 0;

                return;
            }
        }

        uint32_t now = millis();

        // Flush batches on bulk mode transition (functional, not diagnostic)
        if (bulkMode != lastBulkMode) {
            // === DIAGNOSTIC START ===
            static uint32_t bulkStartMs = 0;
            if (bulkMode) {
                bulkStartMs = now;
                log_msg(LOG_DEBUG, "[UDP] Bulk mode ON");
            } else {
                log_msg(LOG_DEBUG, "[UDP] Bulk mode OFF after %ums", now - bulkStartMs);
            }
            // === DIAGNOSTIC END ===

            // Force flush on bulk mode exit
            if (!bulkMode) {
                flushAllBatches();
            }
            lastBulkMode = bulkMode;
        }

        // Process queue: take one packet under the lock, send it without the lock.
        // Packets enqueued meanwhile are picked up in the same pass
        while (true) {
            QueuedPacket item;
            {
                QueueLock lock(queueMutex, pdMS_TO_TICKS(5));
                if (!lock.locked() || packetQueue.empty()) break;
                item = packetQueue.front();
                packetQueue.pop_front();
                currentQueueBytes -= item.packet.size;
            }

            // === DIAGNOSTIC START ===
            // Log SBUS frames being sent via UDP
            if (item.packet.format == DataFormat::FORMAT_SBUS) {
                static uint32_t sbusUdpCount = 0;
                if (++sbusUdpCount % 100 == 0) {
                    log_msg(LOG_DEBUG, "UDP: Sent %u SBUS frames", sbusUdpCount);
                }
            }
            // === DIAGNOSTIC END ===

            // Route packet based on protocol type (using keepWhole flag)
            if (item.packet.hints.keepWhole) {
                // Atomic packet (MAVLink, logs, etc)
                processAtomicPacket(&item, bulkMode, now);
            } else {
                // RAW data packet (can be fragmented)
                processRawPacket(&item, bulkMode, now);
            }

            item.packet.free();
        }

        // Check timeouts for batches
        checkBatchTimeouts(bulkMode, now);
    }
    
    bool isReady() const override {
        return true;  // UDP is always ready (connectionless)
    }
    
    const char* getName() const override {
        return "UDP";
    }
    
    // Get batching statistics for web interface display
    void getBatchingStats(JsonObject& stats) {
        stats["batching"] = enableAtomicBatching;

        if (batchDiag.totalBatches > 0) {
            stats["totalBatches"] = batchDiag.totalBatches;
            float avg = batchDiag.atomicPacketsInBatches / (float)batchDiag.totalBatches;
            stats["avgPacketsPerBatch"] = serialized(String(avg, 1));
            stats["maxPacketsInBatch"] = batchDiag.maxPacketsInBatch;

            float efficiency = (batchDiag.atomicPacketsInBatches * 100.0f) /
                              (totalSent > 0 ? totalSent : 1);
            char effBuf[16];
            snprintf(effBuf, sizeof(effBuf), "%.0f%%", efficiency);
            stats["batchEfficiency"] = effBuf;
        } else {
            stats["totalBatches"] = 0;
            stats["avgPacketsPerBatch"] = "0.0";
            stats["maxPacketsInBatch"] = 0;
            stats["batchEfficiency"] = "0%";
        }
    }
    
    // Returns true when at least one target accepted the datagram
    bool sendUdpDatagram(const uint8_t* data, size_t size) {
        if (size == 0) return true;
        if (!udpTransport || targetCount == 0) return false;

        extern Config config;
        uint16_t port = config.device4_config.port;
        size_t totalSentBytes = 0;
        uint8_t sentCount = 0;

        // Send to all configured targets (manual IPs or broadcast from scheduler)
        for (uint8_t i = 0; i < targetCount; i++) {
            size_t sent = udpTransport->writeTo(data, size, targetIPs[i], port);
            if (sent > 0) {
                totalSentBytes += sent;
                sentCount++;
            }
        }

        if (sentCount == 0) {
            static uint32_t lastFailLog = 0;
            if (millis() - lastFailLog > 5000) {
                log_msg(LOG_WARNING, "[UDP] Send failed (no targets or all failed)");
                lastFailLog = millis();
            }
        } else {
            g_deviceStats.device4.txBytes.fetch_add(totalSentBytes, std::memory_order_relaxed);
            g_deviceStats.device4.txPackets.fetch_add(sentCount, std::memory_order_relaxed);
            g_deviceStats.lastGlobalActivity.store(millis(), std::memory_order_relaxed);
        }
        return sentCount > 0;
    }
};

#endif // UDP_SENDER_H