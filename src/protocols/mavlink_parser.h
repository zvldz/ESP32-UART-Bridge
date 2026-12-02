#pragma once

#include <memory>
#include "protocol_parser.h"
#include "packet_memory_pool.h"
#include "protocol_stats.h"
#include "mavlink_include.h"
#include "rc_channels.h"
#include "../logging.h"

class MavlinkParser : public ProtocolParser {
private:
    PacketMemoryPool* memPool;
    bool routingEnabled = false;  // Cache routing flag
    
    // Target extraction methods
    uint8_t extractTargetSystem(mavlink_message_t* msg);
    uint8_t extractTargetComponent(mavlink_message_t* msg);
    
    // pymavlink structures
    mavlink_message_t rxMessage;        // Current message being parsed
    mavlink_status_t rxStatus;          // Parser status
    uint8_t rxChannel;                  // Channel ID (usually 0)
    
    // Bulk mode detector with decay counter
    class BulkModeDetector {
    private:
        uint32_t recentPackets = 0;      // Counter with decay
        uint32_t lastDecayMs = 0;        // Last decay timestamp
        bool bulkActive = false;         // Current bulk mode state
        uint32_t bulkStartMs = 0;        // When bulk started
        uint32_t bulkEndMs = 0;          // When bulk ended
        
        // Thresholds with hysteresis
        static constexpr uint32_t BULK_ON_THRESHOLD = 20;   // Turn on at 20
        static constexpr uint32_t BULK_OFF_THRESHOLD = 5;   // Turn off at 5
        static constexpr uint32_t DECAY_INTERVAL_MS = 100; // Decay every 100ms
        static constexpr uint32_t PACKET_INCREMENT = 2;     // Add 2 per packet
        
    public:
        BulkModeDetector() : lastDecayMs(millis()) {}
        
        // Call for each relevant packet
        void onPacket(uint32_t msgId) {
            // Count only FTP and PARAM packets
            if (msgId == MAVLINK_MSG_ID_FILE_TRANSFER_PROTOCOL ||
                msgId == MAVLINK_MSG_ID_PARAM_VALUE ||
                msgId == MAVLINK_MSG_ID_PARAM_REQUEST_READ ||
                msgId == MAVLINK_MSG_ID_PARAM_REQUEST_LIST) {
                
                // Increase counter (saturate at 50 to prevent overflow)
                recentPackets = min((uint32_t)50, recentPackets + PACKET_INCREMENT);
                
                // Check activation threshold
                if (!bulkActive && recentPackets >= BULK_ON_THRESHOLD) {
                    bulkActive = true;
                    bulkStartMs = millis();
                    log_msg(LOG_INFO, "Bulk mode ON (counter=%u)", recentPackets);
                }
            }
            
            // Always update decay (for any packet)
            update();
        }
        
        // Update decay counter
        void update() {
            uint32_t now = millis();
            
            // Decay counter every 100ms
            while (now - lastDecayMs >= DECAY_INTERVAL_MS) {
                if (recentPackets > 0) {
                    recentPackets--;
                }
                lastDecayMs += DECAY_INTERVAL_MS;
                
                // Check deactivation threshold
                if (bulkActive && recentPackets < BULK_OFF_THRESHOLD) {
                    bulkActive = false;
                    bulkEndMs = now;
                    uint32_t duration = (bulkEndMs - bulkStartMs) / 1000;
                    log_msg(LOG_INFO, "Bulk mode OFF (counter=%u, duration=%us)", 
                            recentPackets, duration);
                }
            }
        }
        
        bool isActive() const { return bulkActive; }
        uint32_t getCounter() const { return recentPackets; }
        
        void reset() {
            recentPackets = 0;
            bulkActive = false;
            lastDecayMs = millis();
            bulkStartMs = 0;
            bulkEndMs = 0;
        }
    };
    
    BulkModeDetector bulkDetector;  // Instance of bulk detector

    // === DIAGNOSTIC START ===
    struct DiagnosticCounters {
        uint32_t totalParsed = 0;
        uint32_t highLatencyWarnings = 0;
        uint32_t lastReportTimeMs = 0;
    } diagCounters;
    // === DIAGNOSTIC END ===

public:
    MavlinkParser(uint8_t channel = 0) : rxChannel(channel) {
        memPool = PacketMemoryPool::getInstance();
        
        // Initialize pymavlink status
        memset(&rxStatus, 0, sizeof(rxStatus));
        memset(&rxMessage, 0, sizeof(rxMessage));

        log_msg(LOG_DEBUG, "pymav: Parser initialized (channel=%u)", rxChannel);
    }
    
    virtual ~MavlinkParser() = default;
    
    // Main parse method - simplified byte-wise parsing
    ParseResult parse(CircularBuffer* buffer, uint32_t currentTime) override {
        ParseResult result;
        
        size_t available = buffer->available();
        if (available == 0) {
            return result;
        }
        
        // Get view - up to 296 bytes (MAVLink max + margin)
        const size_t MAVLINK_MAX_FRAME = 296;
        size_t needed = min(available, MAVLINK_MAX_FRAME);
        auto view = buffer->getContiguousForParser(needed);
        
        if (!view.ptr || view.safeLen == 0) {
            return result;
        }
        
        // Temporary storage for packets (on the stack: no heap allocation per call)
        constexpr size_t maxPackets = 10;
        ParsedPacket tempPackets[maxPackets];
        size_t packetCount = 0;
        
        // Bytes to consume: the whole view, unless the packet cap is reached first
        size_t consumed = view.safeLen;

        // Feed each byte to pymavlink parser (STANDARD APPROACH)
        for (size_t i = 0; i < view.safeLen; i++) {
            uint8_t byte = view.ptr[i];
            
            // Byte-wise framing. mavlink_frame_char() reports a bad CRC instead of
            // hiding it (as mavlink_parse_char() does), so a message missing from
            // our headers can be told apart from a damaged one
            uint8_t parseResult = mavlink_frame_char(rxChannel, byte, &rxMessage, &rxStatus);
            if (parseResult == MAVLINK_FRAMING_BAD_CRC && isUnknownV2Message(rxMessage)) {
                // A message newer than our headers: its CRC cannot be checked
                // without the CRC_EXTRA seed. Forward it as received (the library
                // keeps the wire CRC for re-serialization); the receiver, which
                // knows the message, checks it
                parseResult = MAVLINK_FRAMING_OK;
                noteUnknownMessage(rxMessage.msgid, currentTime);
            } else if (parseResult == MAVLINK_FRAMING_BAD_CRC ||
                       parseResult == MAVLINK_FRAMING_BAD_SIGNATURE) {
                // Same recovery as mavlink_parse_char(): count the error, restart
                // the channel, and resync if this byte is itself a start marker
                mavlink_status_t* chanStatus = mavlink_get_channel_status(rxChannel);
                mavlink_message_t* chanMsg = mavlink_get_channel_buffer(rxChannel);
                chanStatus->parse_error++;
                chanStatus->msg_received = MAVLINK_FRAMING_INCOMPLETE;
                chanStatus->parse_state = MAVLINK_PARSE_STATE_IDLE;
                if (byte == MAVLINK_STX) {
                    chanStatus->parse_state = MAVLINK_PARSE_STATE_GOT_STX;
                    chanMsg->len = 0;
                    mavlink_start_checksum(chanMsg);
                }
                parseResult = MAVLINK_FRAMING_INCOMPLETE;
            }

            // Count detection errors (CRC, signature, bad length / flags).
            // mavlink_parse_char() hides BAD_CRC / BAD_SIGNATURE by returning 0,
            // but the library publishes the number of parse errors seen since the
            // previous call in packet_rx_drop_count (a CRC error shows up with
            // the next byte). Clear it so a stale value is never counted twice
            if (rxStatus.packet_rx_drop_count) {
                if (stats) {
                    for (uint16_t e = 0; e < rxStatus.packet_rx_drop_count; e++) {
                        stats->onDetectionError();
                    }
                }
                rxStatus.packet_rx_drop_count = 0;
            }

            if (parseResult == MAVLINK_FRAMING_OK) {
                // === DIAGNOSTIC BLOCK START ===
                // Log sequence gaps (rate limited)
                static uint8_t lastSeq[256] = {0};  // Per sysid
                static uint32_t gapCount = 0;
                static uint32_t lastGapLog = 0;

                uint8_t sysid = rxMessage.sysid;
                uint8_t seq = rxMessage.seq;
                uint8_t expected = lastSeq[sysid] + 1;

                if (lastSeq[sysid] != 0 && seq != expected) {
                    gapCount++;
                    uint32_t now = millis();
                    
                    // Log first 10 gaps or every 5 seconds
                    if (gapCount <= 10 || (now - lastGapLog > 5000)) {
                        log_msg(LOG_INFO, "[SEQ] Gap #%u: sysid=%d jumped %d->%d (lost=%d)", 
                                gapCount, sysid, lastSeq[sysid], seq, 
                                (seq > expected) ? (seq - expected) : (256 + seq - expected));
                        lastGapLog = now;
                    }
                }
                lastSeq[sysid] = seq;
                // === DIAGNOSTIC BLOCK END ===
                
                // Complete message received
                bulkDetector.onPacket(rxMessage.msgid);
                
                if (packetCount < maxPackets) {
                    handleParsedMessage(&rxMessage, currentTime,
                                      tempPackets, packetCount, maxPackets);
                }

                // Packet cap reached: stop right after this complete frame and
                // consume only up to here. The parser is back in its idle state,
                // so the next call resumes cleanly with the following frame -
                // frames beyond the cap are deferred, never dropped
                if (packetCount >= maxPackets) {
                    consumed = i + 1;
                    break;
                }
            }
            // Note: Ignore MAVLINK_FRAMING_INCOMPLETE
            // pymavlink handles all states internally
        }

        result.bytesConsumed = consumed;
        
        // Copy packets to result
        if (packetCount > 0) {
            result.packets = new (std::nothrow) ParsedPacket[packetCount];
            if (result.packets) {
                result.count = packetCount;
                memcpy(result.packets, tempPackets, sizeof(ParsedPacket) * packetCount);
            } else {
                // Out of memory: return the packet data to the pool and drop the
                // packets. The bytes stay consumed - the frames are already decoded
                // and cannot be fed to the parser again
                for (size_t i = 0; i < packetCount; i++) {
                    tempPackets[i].free();
                }
                noteOutOfMemory(packetCount);
            }
        }
        
        // Update bulk detector
        bulkDetector.update();
        
        
        return result;
    }
    
    void reset() override {
        // Reset pymavlink parser state
        memset(&rxStatus, 0, sizeof(rxStatus));
        memset(&rxMessage, 0, sizeof(rxMessage));
        
        // Reset bulk detector
        bulkDetector.reset();
        
        log_msg(LOG_DEBUG, "pymav: Parser reset");
    }
    
    const char* getName() const override {
        return "MAVLink/pymav";
    }
    
    size_t getMinimumBytes() const override {
        return 3;  // STX + length + ...
    }
    
    // Extended timeout for bulk transfers
    bool requiresExtendedTimeout() const override {
        return bulkDetector.isActive();
    }

    // Get current burst mode state from detector
    bool isBurstActive() const override {
        return bulkDetector.isActive();
    }
    
    // Set routing mode
    void setRoutingEnabled(bool enabled) { routingEnabled = enabled; }

private:
    // Messages forwarded without a CRC check (unknown to our headers)
    uint32_t unknownForwarded = 0;
    uint32_t lastUnknownMsgId = 0;
    uint32_t lastUnknownLogMs = 0;

    // A complete MAVLink 2 frame whose message ID our headers do not define.
    // Limited to IDs above 255: every message added since MAVLink 1 ran out of
    // IDs is above it, and the limit keeps most line noise (random "frames"
    // with low IDs, false v1 frames) out of the forwarded stream
    static bool isUnknownV2Message(const mavlink_message_t& msg) {
        return msg.magic == MAVLINK_STX && msg.msgid > 255 &&
               mavlink_get_msg_entry(msg.msgid) == nullptr;
    }

    // Count forwarded unknown messages; report at most once per 10 s
    void noteUnknownMessage(uint32_t msgid, uint32_t now) {
        unknownForwarded++;
        lastUnknownMsgId = msgid;
        if (now - lastUnknownLogMs >= 10000) {
            log_msg(LOG_INFO, "MAVLink: forwarded %u message(s) with an ID unknown to this firmware (last ID %u)",
                    (unsigned)unknownForwarded, (unsigned)lastUnknownMsgId);
            unknownForwarded = 0;
            lastUnknownLogMs = now;
        }
    }

    // Handle successfully parsed message
    void handleParsedMessage(mavlink_message_t* msg, uint32_t currentTime,
                            ParsedPacket* tempPackets, size_t& packetCount, 
                            size_t maxPackets) {
        if (packetCount >= maxPackets) {
            return;  // Buffer full
        }
        
        // Calculate total packet size
        uint16_t packetLen = mavlink_msg_get_send_buffer_length(msg);
        
        // Allocate memory from pool
        size_t allocSize;
        uint8_t* packetData = (uint8_t*)memPool->allocate(packetLen, allocSize);
        
        if (!packetData) {
            noteOutOfMemory(1);
            return;
        }
        
        // Serialize message to buffer. A v2 frame is re-trimmed of trailing zero
        // payload bytes while keeping the received checksum, so a sender that
        // does not trim (all standard MAVLink libraries do) would produce a
        // frame that fails the CRC at the receiver
        uint16_t len = mavlink_msg_to_send_buffer(packetData, msg);
        
        // Fill packet structure
        tempPackets[packetCount].data = packetData;
        tempPackets[packetCount].size = len;
        tempPackets[packetCount].allocSize = allocSize;
        tempPackets[packetCount].pool = memPool;

        // Set protocol type
        tempPackets[packetCount].protocol = PacketProtocol::MAVLINK;
        tempPackets[packetCount].format = DataFormat::FORMAT_MAVLINK;
        
        // Set protocol fields
        tempPackets[packetCount].protocolMsgId = msg->msgid;

        // Set routing data
        tempPackets[packetCount].routing.mavlink.sysId = msg->sysid;
        tempPackets[packetCount].routing.mavlink.compId = msg->compid;
        
        // Extract targets only if routing is enabled
        if (routingEnabled) {
            tempPackets[packetCount].routing.mavlink.targetSys = extractTargetSystem(msg);
            tempPackets[packetCount].routing.mavlink.targetComp = extractTargetComponent(msg);
        } else {
            tempPackets[packetCount].routing.mavlink.targetSys = 0;
            tempPackets[packetCount].routing.mavlink.targetComp = 0;
        }
        
        // Physical interface will be set by pipeline
        tempPackets[packetCount].physicalInterface = 0xFF;  // Invalid until set
        tempPackets[packetCount].parseTimeMicros = micros();

        // Extract RC channels for web monitor
        if (msg->msgid == MAVLINK_MSG_ID_RC_CHANNELS) {
            mavlink_rc_channels_t rc;
            mavlink_msg_rc_channels_decode(msg, &rc);
            const uint16_t ch[] = { rc.chan1_raw, rc.chan2_raw, rc.chan3_raw, rc.chan4_raw,
                                    rc.chan5_raw, rc.chan6_raw, rc.chan7_raw, rc.chan8_raw,
                                    rc.chan9_raw, rc.chan10_raw, rc.chan11_raw, rc.chan12_raw,
                                    rc.chan13_raw, rc.chan14_raw, rc.chan15_raw, rc.chan16_raw };
            for (int i = 0; i < RC_CHANNEL_COUNT; i++) rcChannels.channels[i] = ch[i];
            rcChannels.lastUpdateMs = millis();
        } else if (msg->msgid == MAVLINK_MSG_ID_RC_CHANNELS_OVERRIDE) {
            mavlink_rc_channels_override_t rc;
            mavlink_msg_rc_channels_override_decode(msg, &rc);
            const uint16_t ch[] = { rc.chan1_raw, rc.chan2_raw, rc.chan3_raw, rc.chan4_raw,
                                    rc.chan5_raw, rc.chan6_raw, rc.chan7_raw, rc.chan8_raw,
                                    rc.chan9_raw, rc.chan10_raw, rc.chan11_raw, rc.chan12_raw,
                                    rc.chan13_raw, rc.chan14_raw, rc.chan15_raw, rc.chan16_raw };
            for (int i = 0; i < RC_CHANNEL_COUNT; i++) rcChannels.channels[i] = ch[i];
            rcChannels.lastUpdateMs = millis();
        }

        diagCounters.totalParsed++;

        // Hints for optimization
        tempPackets[packetCount].hints.keepWhole = true;
        tempPackets[packetCount].hints.canFragment = false;
        
        packetCount++;
        
        // Update statistics
        if (stats) {
            stats->onPacketDetected(len, currentTime);
        }
    }

private:
    // Packets dropped because memory ran out: counted in the protocol stats
    // (shown as Dropped in the web UI) and logged at most once per second
    uint32_t oomLostSinceLog = 0;
    uint32_t lastOomLogMs = 0;

    void noteOutOfMemory(size_t lost) {
        if (stats) {
            stats->onPacketLostNoMemory(lost);
        }
        oomLostSinceLog += lost;
        uint32_t now = millis();
        if (now - lastOomLogMs >= 1000) {
            log_msg(LOG_WARNING, "pymav: out of memory, %u packets dropped", (unsigned)oomLostSinceLog);
            oomLostSinceLog = 0;
            lastOomLogMs = now;
        }
    }
};