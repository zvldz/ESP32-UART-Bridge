// CRSF/ELRS Frame Parser with text and binary output
// Parses CRSF frames from CircularBuffer, sends to registered outputs:
//   - Text outputs: human-readable format with per-output RC rate limiting
//   - Binary outputs: raw CRSF frames forwarded as-is (no rate limiting)
#pragma once

#include "protocol_parser.h"
#include "crsf_protocol.h"
#include "rc_channels.h"
#include "packet_sender.h"
#include "../config.h"
#include "../device_stats.h"
#include "../logging.h"
#include <vector>
#include <stdio.h>

// Forward declarations
extern Config config;

// Text output buffer: longest line is RC with 16 channels
// "RC " + 16*5 + 15 commas + "\r\n" + null = ~100 bytes, round up
static constexpr size_t CRSF_TEXT_BUFFER_SIZE = 200;

class CrsfParser : public ProtocolParser {
private:
    uint32_t validFrames;
    uint32_t invalidFrames;
    uint32_t crcErrors;
    uint32_t lastFrameTime;

    // Per-output rate limiting and filtering for text outputs
    struct CrsfOutput {
        PacketSender* sender;
        uint32_t rateIntervalMs;
        uint32_t nextRcSendMs;  // Rate limiter schedule (rateLimitAllow)
        uint8_t crsfFilter;      // Bitmask: which frame groups to output
    };
    std::vector<CrsfOutput> textOutputs;

    // Map CRSF frame type to filter bitmask bit
    static uint8_t getFilterBit(uint8_t type) {
        switch (type) {
            case CRSF_TYPE_RC_CHANNELS:  return CRSF_FILTER_RC;
            case CRSF_TYPE_LINK_STATS:   return CRSF_FILTER_LINK_STATS;
            case CRSF_TYPE_BATTERY:      return CRSF_FILTER_BATTERY;
            case CRSF_TYPE_GPS:          return CRSF_FILTER_GPS;
            case CRSF_TYPE_BARO_ALT:     return CRSF_FILTER_GPS;  // Grouped with GPS
            case CRSF_TYPE_ATTITUDE:     return CRSF_FILTER_ATTITUDE;
            case CRSF_TYPE_FLIGHT_MODE:  return CRSF_FILTER_FLIGHT_MODE;
            default: return 0;  // Unknown types filtered out
        }
    }

    // Sign prefix for fixed-point text output. Integer and fraction parts are
    // printed from the magnitude, so values in (-1, 0) keep their '-' (a plain
    // "x / scale" integer part is 0 there and the sign would be lost)
    static const char* signPrefix(long long v) { return (v < 0) ? "-" : ""; }

    // CRSF attitude (radians * 10000) to degrees * 10, rounded half away from zero:
    // deg10 = v * (180 / pi) / 1000 = v * 0.0573
    static int radX10000ToDeg10(int16_t v) {
        long p = (long)v * 573L;
        return (int)((p + (p < 0 ? -5000L : 5000L)) / 10000L);
    }

    // Binary outputs: raw CRSF frames forwarded without conversion (no rate limiting)
    std::vector<PacketSender*> binaryOutputs;

    // Text output buffer
    char textBuf[CRSF_TEXT_BUFFER_SIZE];

    // Format RC channels frame to text: "RC 1500,1500,...\r\n"
    size_t formatRcChannels(const uint8_t* payload, size_t payloadLen) {
        if (payloadLen < CRSF_RC_PAYLOAD_SIZE) return 0;

        uint16_t channels[CRSF_RC_CHANNELS];
        unpackCrsfChannels(payload, channels);

        int len = snprintf(textBuf, sizeof(textBuf),
            "RC %d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\r\n",
            crsfToUs(channels[0]),  crsfToUs(channels[1]),
            crsfToUs(channels[2]),  crsfToUs(channels[3]),
            crsfToUs(channels[4]),  crsfToUs(channels[5]),
            crsfToUs(channels[6]),  crsfToUs(channels[7]),
            crsfToUs(channels[8]),  crsfToUs(channels[9]),
            crsfToUs(channels[10]), crsfToUs(channels[11]),
            crsfToUs(channels[12]), crsfToUs(channels[13]),
            crsfToUs(channels[14]), crsfToUs(channels[15]));

        return (len > 0 && (size_t)len < sizeof(textBuf)) ? len : 0;
    }

    // Format Link Statistics: "LQ upRSSI,upLQ,upSNR,rfMode,txPower,dnRSSI,dnLQ,dnSNR\r\n"
    size_t formatLinkStats(const uint8_t* payload, size_t payloadLen) {
        if (payloadLen < 10) return 0;

        // CRSF Link Statistics payload (10 bytes):
        // [0] uplink RSSI Ant1 (dBm, value is negative, stored unsigned)
        // [1] uplink RSSI Ant2
        // [2] uplink Link Quality (%)
        // [3] uplink SNR (dB, signed)
        // [4] active antenna
        // [5] RF mode
        // [6] uplink TX power (index)
        // [7] downlink RSSI (dBm, unsigned)
        // [8] downlink Link Quality (%)
        // [9] downlink SNR (dB, signed)
        int len = snprintf(textBuf, sizeof(textBuf),
            "LQ -%d,%d,%d,%d,%d,-%d,%d,%d\r\n",
            payload[0], payload[2], (int8_t)payload[3],
            payload[5], payload[6],
            payload[7], payload[8], (int8_t)payload[9]);

        return (len > 0 && (size_t)len < sizeof(textBuf)) ? len : 0;
    }

    // Format Battery: "BAT voltage,current,mAh,remaining\r\n"
    size_t formatBattery(const uint8_t* payload, size_t payloadLen) {
        if (payloadLen < 8) return 0;

        // Battery payload (8 bytes):
        // [0-1] voltage (big-endian, in 0.1V)
        // [2-3] current (big-endian, in 0.1A)
        // [4-6] capacity used (big-endian, in mAh)
        // [7]   remaining (%)
        uint16_t voltage = (payload[0] << 8) | payload[1];
        uint16_t current = (payload[2] << 8) | payload[3];
        uint32_t capacity = (payload[4] << 16) | (payload[5] << 8) | payload[6];

        int len = snprintf(textBuf, sizeof(textBuf),
            "BAT %d.%d,%d.%d,%lu,%d\r\n",
            voltage / 10, voltage % 10,
            current / 10, current % 10,
            (unsigned long)capacity, payload[7]);

        return (len > 0 && (size_t)len < sizeof(textBuf)) ? len : 0;
    }

    // Format GPS: "GPS lat,lon,groundspeed,heading,alt,sats\r\n"
    size_t formatGps(const uint8_t* payload, size_t payloadLen) {
        if (payloadLen < 15) return 0;

        // GPS payload (15 bytes, big-endian):
        // [0-3]   latitude (degrees * 1e7, signed)
        // [4-7]   longitude (degrees * 1e7, signed)
        // [8-9]   groundspeed (km/h * 10)
        // [10-11]  heading (degrees * 100)
        // [12-13]  altitude (meters + 1000m offset)
        // [14]     satellites
        int32_t lat = (int32_t)(((uint32_t)payload[0] << 24) | (payload[1] << 16) | (payload[2] << 8) | payload[3]);
        int32_t lon = (int32_t)(((uint32_t)payload[4] << 24) | (payload[5] << 16) | (payload[6] << 8) | payload[7]);
        uint16_t speed = (payload[8] << 8) | payload[9];
        uint16_t heading = (payload[10] << 8) | payload[11];
        int16_t alt = ((payload[12] << 8) | payload[13]) - 1000;

        // Integer and fraction from the magnitude, sign printed separately:
        // lat / 1e7 alone loses the '-' for coordinates in (-1, 0)
        long long alat = (lat < 0) ? -(long long)lat : lat;
        long long alon = (lon < 0) ? -(long long)lon : lon;

        int len = snprintf(textBuf, sizeof(textBuf),
            "GPS %s%ld.%07ld,%s%ld.%07ld,%d.%d,%d.%02d,%d,%d\r\n",
            signPrefix(lat), (long)(alat / 10000000LL), (long)(alat % 10000000LL),
            signPrefix(lon), (long)(alon / 10000000LL), (long)(alon % 10000000LL),
            speed / 10, speed % 10,
            heading / 100, heading % 100,
            alt, payload[14]);

        return (len > 0 && (size_t)len < sizeof(textBuf)) ? len : 0;
    }

    // Format Attitude: "ATT pitch,roll,yaw\r\n"
    size_t formatAttitude(const uint8_t* payload, size_t payloadLen) {
        if (payloadLen < 6) return 0;

        // Attitude payload (6 bytes, big-endian):
        // [0-1] pitch (radians * 10000, signed)
        // [2-3] roll (radians * 10000, signed)
        // [4-5] yaw (radians * 10000, signed)
        int16_t pitch = (int16_t)((payload[0] << 8) | payload[1]);
        int16_t roll  = (int16_t)((payload[2] << 8) | payload[3]);
        int16_t yaw   = (int16_t)((payload[4] << 8) | payload[5]);

        int pitchDeg10 = radX10000ToDeg10(pitch);
        int rollDeg10  = radX10000ToDeg10(roll);
        int yawDeg10   = radX10000ToDeg10(yaw);

        int len = snprintf(textBuf, sizeof(textBuf),
            "ATT %s%d.%d,%s%d.%d,%s%d.%d\r\n",
            signPrefix(pitchDeg10), abs(pitchDeg10) / 10, abs(pitchDeg10) % 10,
            signPrefix(rollDeg10),  abs(rollDeg10) / 10,  abs(rollDeg10) % 10,
            signPrefix(yawDeg10),   abs(yawDeg10) / 10,   abs(yawDeg10) % 10);

        return (len > 0 && (size_t)len < sizeof(textBuf)) ? len : 0;
    }

    // Format Flight Mode: "FM modename\r\n"
    size_t formatFlightMode(const uint8_t* payload, size_t payloadLen) {
        if (payloadLen < 1) return 0;

        // Flight mode is a null-terminated string
        size_t maxStr = (payloadLen < 20) ? payloadLen : 20;

        int len = snprintf(textBuf, sizeof(textBuf), "FM ");
        for (size_t i = 0; i < maxStr && payload[i] != 0; i++) {
            if (len < (int)sizeof(textBuf) - 3) {
                textBuf[len++] = payload[i];
            }
        }
        textBuf[len++] = '\r';
        textBuf[len++] = '\n';
        textBuf[len] = '\0';

        return len;
    }

    // Format Baro Altitude: "ALT altitude,vario\r\n"
    size_t formatBaroAlt(const uint8_t* payload, size_t payloadLen) {
        if (payloadLen < 2) return 0;

        // Baro altitude payload (big-endian), vario part is optional:
        // [0-1] altitude: bit15=0 -> dm + 10000 offset, bit15=1 -> metres
        // [2]   vario as int8, log-packed (Betaflight, ArduPilot; 3-byte payload)
        // [2-3] vario as int16, cm/s (4-byte payload variant)
        uint16_t altRaw = (payload[0] << 8) | payload[1];
        int32_t altDm = (altRaw & 0x8000) ? (int32_t)(altRaw & 0x7FFF) * 10
                                          : (int32_t)altRaw - 10000;
        int32_t varioCms = 0;
        if (payloadLen >= 4) {
            varioCms = (int16_t)((payload[2] << 8) | payload[3]);
        } else if (payloadLen == 3) {
            // Inverse of the sender's compression: |v| = Kl * (e^(|b| * Kr) - 1)
            int8_t packed = (int8_t)payload[2];
            int32_t mag = lroundf(100.0f * (expf(abs((int)packed) * 0.026f) - 1.0f));
            varioCms = (packed < 0) ? -mag : mag;
        }

        int len = snprintf(textBuf, sizeof(textBuf),
            "ALT %s%d.%d,%s%d.%02d\r\n",
            signPrefix(altDm),    (int)(abs(altDm) / 10),     (int)(abs(altDm) % 10),
            signPrefix(varioCms), (int)(abs(varioCms) / 100), (int)(abs(varioCms) % 100));

        return (len > 0 && (size_t)len < sizeof(textBuf)) ? len : 0;
    }

    // Send telemetry text to filtered text outputs (no rate limiting)
    void sendTextToOutputs(size_t textLen, uint8_t filterBit) {
        if (textLen == 0 || textOutputs.empty()) return;

        for (auto& out : textOutputs) {
            if (out.crsfFilter & filterBit) {
                out.sender->sendDirect((const uint8_t*)textBuf, textLen);
            }
        }
    }

    // Send RC channels text with per-output rate limiting and filter check
    void sendTextRcToOutputs(size_t textLen) {
        if (textLen == 0 || textOutputs.empty()) return;

        uint32_t now = millis();
        for (auto& out : textOutputs) {
            if (!(out.crsfFilter & CRSF_FILTER_RC)) continue;
            if (!rateLimitAllow(out.nextRcSendMs, out.rateIntervalMs, now)) {
                continue;
            }
            out.sender->sendDirect((const uint8_t*)textBuf, textLen);
        }
    }

    // Send raw CRSF frame to all binary outputs (no rate limiting, full throughput)
    void sendRawToOutputs(const uint8_t* data, size_t len) {
        if (len == 0 || binaryOutputs.empty()) return;

        for (auto* sender : binaryOutputs) {
            sender->sendDirect(data, len);
        }
    }

    // Process a valid CRSF frame (type + payload already validated)
    void processFrame(uint8_t type, const uint8_t* payload, size_t payloadLen) {
        size_t textLen = 0;

        switch (type) {
            case CRSF_TYPE_RC_CHANNELS: {
                // Always update shared RC channel data for web UI monitor
                if (payloadLen >= CRSF_RC_PAYLOAD_SIZE) {
                    uint16_t raw[16];
                    unpackCrsfChannels(payload, raw);
                    for (int i = 0; i < 16; i++) rcChannels.channels[i] = crsfToUs(raw[i]);
                    rcChannels.lastUpdateMs = millis();
                }
                textLen = formatRcChannels(payload, payloadLen);
                sendTextRcToOutputs(textLen);  // Per-output rate limiting + filter
                return;
            }
            case CRSF_TYPE_LINK_STATS:
                textLen = formatLinkStats(payload, payloadLen);
                break;
            case CRSF_TYPE_BATTERY:
                textLen = formatBattery(payload, payloadLen);
                break;
            case CRSF_TYPE_GPS:
                textLen = formatGps(payload, payloadLen);
                break;
            case CRSF_TYPE_ATTITUDE:
                textLen = formatAttitude(payload, payloadLen);
                break;
            case CRSF_TYPE_FLIGHT_MODE:
                textLen = formatFlightMode(payload, payloadLen);
                break;
            case CRSF_TYPE_BARO_ALT:
                textLen = formatBaroAlt(payload, payloadLen);
                break;
            default:
                return;  // Unknown frame type — skip
        }

        sendTextToOutputs(textLen, getFilterBit(type));
    }

public:
    CrsfParser() :
        validFrames(0),
        invalidFrames(0),
        crcErrors(0),
        lastFrameTime(0) {
        log_msg(LOG_INFO, "CrsfParser created (420000 baud, CRC8 DVB-S2)");
    }

    // Register text output with independent RC rate and filter (called during pipeline setup)
    void registerTextOutput(PacketSender* sender, uint8_t rateHz = 50, uint8_t filter = CRSF_FILTER_ALL) {
        if (!sender) return;
        CrsfOutput out;
        out.sender = sender;
        out.rateIntervalMs = (rateHz > 0 && rateHz <= 100) ? (1000 / rateHz) : 0;
        out.nextRcSendMs = 0;
        out.crsfFilter = filter;
        textOutputs.push_back(out);
        log_msg(LOG_INFO, "CRSF text output: %s (%d Hz, filter: 0x%02X, total: %zu)", sender->getName(), rateHz, filter, textOutputs.size());
    }

    // Register binary output for raw CRSF frame forwarding (no rate limiting)
    void registerBinaryOutput(PacketSender* sender) {
        if (!sender) return;
        binaryOutputs.push_back(sender);
        log_msg(LOG_INFO, "CRSF binary output: %s (total: %zu)", sender->getName(), binaryOutputs.size());
    }

    // Fast path: parse CRSF frames from circular buffer
    bool tryFastProcess(CircularBuffer* buffer, BridgeContext* ctx) override {
        size_t avail = buffer->available();
        if (avail < CRSF_MIN_FRAME_SIZE) return false;

        // Peek at first 2 bytes: address + length
        ContiguousView view = buffer->getContiguousForParser(
            (avail < CRSF_MAX_FRAME_SIZE) ? avail : CRSF_MAX_FRAME_SIZE);
        if (view.safeLen < 2) return false;

        uint8_t addr = view.ptr[0];
        uint8_t frameLen = view.ptr[1];  // Length includes type + payload + CRC

        // Validate address
        if (!crsfIsValidAddress(addr)) {
            buffer->consume(1);  // Resync
            return true;
        }

        // Validate length (min 2: type + CRC, max 62: fits in 64-byte frame)
        if (frameLen < 2 || frameLen > 62) {
            buffer->consume(1);  // Resync
            invalidFrames++;
            return true;
        }

        // Total frame size: addr + len byte + (type + payload + CRC)
        size_t totalSize = 2 + frameLen;

        // Wait for complete frame
        if (avail < totalSize) return false;

        // Re-get view with exact frame size
        if (view.safeLen < totalSize) {
            view = buffer->getContiguousForParser(totalSize);
            if (view.safeLen < totalSize) return false;
        }

        // CRC8 over type + payload (bytes 2..totalSize-2)
        uint8_t crc = crsfCrc8(&view.ptr[2], frameLen - 1);
        uint8_t expectedCrc = view.ptr[totalSize - 1];

        if (crc != expectedCrc) {
            buffer->consume(1);  // Resync on CRC error
            crcErrors++;
            invalidFrames++;
            return true;
        }

        // Valid frame — extract type and payload
        uint8_t type = view.ptr[2];
        const uint8_t* payload = &view.ptr[3];
        size_t payloadLen = frameLen - 2;  // Subtract type and CRC

        // Forward raw frame to binary outputs BEFORE consume (view.ptr still valid)
        sendRawToOutputs(view.ptr, totalSize);

        // Consume frame from buffer
        buffer->consume(totalSize);

        validFrames++;
        lastFrameTime = millis();

        // Device 1 rxBytes is counted when the bytes are read from the UART,
        // so only the activity timestamp is refreshed here
        g_deviceStats.lastGlobalActivity.store(millis(), std::memory_order_relaxed);

        // Process and output as text
        processFrame(type, payload, payloadLen);

        return true;
    }

    // Fallback parse (not enough data — wait)
    ParseResult parse(CircularBuffer* buffer, uint32_t currentTime) override {
        ParseResult result;
        result.packets = nullptr;
        result.count = 0;
        result.bytesConsumed = 0;
        return result;
    }

    void reset() override {
        validFrames = 0;
        invalidFrames = 0;
        crcErrors = 0;
        lastFrameTime = 0;
    }

    const char* getName() const override { return "CRSF"; }
    size_t getMinimumBytes() const override { return CRSF_MIN_FRAME_SIZE; }

    // Statistics
    uint32_t getValidFrames() const { return validFrames; }
    uint32_t getInvalidFrames() const { return invalidFrames; }
    uint32_t getCrcErrors() const { return crcErrors; }
    uint32_t getLastFrameTime() const { return lastFrameTime; }
};
