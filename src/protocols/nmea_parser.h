#ifndef NMEA_PARSER_H
#define NMEA_PARSER_H

#include "protocol_parser.h"
#include "packet_memory_pool.h"
#include "../config.h"
#include "../leds.h"
#include "../logging.h"
#include <Arduino.h>
#include <new>

extern Config config;

// NMEA 0183 parser: splits the stream into lines and passes on only valid
// sentences. A valid sentence:
//   - starts with '$' (talker / proprietary) or '!' (AIS: VDM, VDO)
//   - has '*' followed by the two-hex-digit XOR checksum of the payload
//   - is terminated by CR, LF or CRLF (the terminator is kept in the packet)
// Bytes before a sentence start (binary UBX frames, noise) are skipped up to
// the next '$' / '!' in one step; a broken sentence glued to the next one
// (no terminator in between) costs only itself, not the sentence after it.
// With gnssJammingLed on, Quectel $PQTMJAMMINGSTATUS reports in the valid
// sentences drive the RGB LED (the sentences are passed on unchanged).
class NmeaParser : public ProtocolParser {
private:
    static constexpr size_t MAX_SENTENCE_LENGTH = 128;  // NMEA max is 82, be generous
    static constexpr size_t MIN_SENTENCE_LENGTH = 7;    // "$A*HH" + terminator margin

    PacketMemoryPool* memPool;

    // A located line: lineEnd is the index just past the terminator (0 = no
    // complete line yet), payloadLen is the length excluding the terminator
    struct LineSpan {
        size_t lineEnd;
        size_t payloadLen;
    };

    static bool isSentenceStart(uint8_t c) { return c == '$' || c == '!'; }

    static int hexValue(uint8_t c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    }

    // Locate the next line end and its payload length (without CR/LF/CRLF).
    // lineEnd == 0 if the line is not complete yet
    static LineSpan findLine(const uint8_t* p, size_t len) {
        for (size_t i = 0; i < len; i++) {
            if (p[i] == '\n') {
                size_t plen = i;
                if (plen > 0 && p[plen - 1] == '\r') plen--;
                return {i + 1, plen};
            }
            if (p[i] == '\r') {
                if (i + 1 < len && p[i + 1] == '\n') {
                    return {i + 2, i};  // CRLF
                }
                // A lone CR at the end of the view may be the first half of
                // CRLF: wait for the next byte unless the view is full
                if (i + 1 == len && len < MAX_SENTENCE_LENGTH) {
                    return {0, 0};
                }
                return {i + 1, i};      // standalone CR
            }
        }
        return {0, 0};
    }

    // Validate a sentence in [p, p+len) without its terminator: printable ASCII
    // only (binary noise can match the one-byte checksum by chance), and the
    // XOR checksum of the bytes between the start char and '*' must match the
    // two hex digits
    static bool isValidSentence(const uint8_t* p, size_t len) {
        if (len < MIN_SENTENCE_LENGTH - 2) return false;
        if (!isSentenceStart(p[0])) return false;
        for (size_t i = 1; i < len; i++) {
            if (p[i] < 0x20 || p[i] > 0x7E) return false;
        }

        uint8_t checksum = 0;
        size_t star = 0;
        for (size_t i = 1; i < len; i++) {
            if (p[i] == '*') { star = i; break; }
            checksum ^= p[i];
        }
        if (star == 0 || star + 3 > len) return false;

        int hi = hexValue(p[star + 1]);
        int lo = hexValue(p[star + 2]);
        if (hi < 0 || lo < 0) return false;
        return checksum == (uint8_t)((hi << 4) | lo);
    }

    // Quectel jamming report "$PQTMJAMMINGSTATUS,<MsgVer>,<Status>*CS" in a
    // validated sentence (without terminator): pass Status 0..3 to the LED
    static void checkJammingStatus(const uint8_t* p, size_t len) {
        static const char PREFIX[] = "$PQTMJAMMINGSTATUS,";
        const size_t prefixLen = sizeof(PREFIX) - 1;
        if (len <= prefixLen || memcmp(p, PREFIX, prefixLen) != 0) return;
        size_t i = prefixLen;
        while (i < len && p[i] != ',' && p[i] != '*') i++;  // Skip MsgVer
        if (i + 2 >= len || p[i] != ',') return;
        uint8_t digit = p[i + 1];
        uint8_t after = p[i + 2];
        if (digit < '0' || digit > '3' || (after != '*' && after != ',')) return;
        led_set_jamming_status(digit - '0');
    }

public:
    NmeaParser() : memPool(PacketMemoryPool::getInstance()) {
        log_msg(LOG_INFO, "NmeaParser created");
    }

    // One sentence per call. Invalid lines and skipped bytes are counted as
    // detection errors; out of memory leaves the data for the next pass
    ParseResult parse(CircularBuffer* buffer, uint32_t currentTime) override {
        ParseResult result;
        result.count = 0;
        result.bytesConsumed = 0;

        size_t avail = buffer->available();
        if (avail == 0) return result;

        size_t searchLen = std::min(avail, MAX_SENTENCE_LENGTH);
        ContiguousView view = buffer->getContiguousForParser(searchLen);
        if (view.safeLen == 0) return result;
        const uint8_t* p = view.ptr;

        // Not at a sentence start: skip to the next '$' / '!' (or the whole view)
        if (!isSentenceStart(p[0])) {
            size_t skip = 1;
            while (skip < view.safeLen && !isSentenceStart(p[skip])) skip++;
            result.bytesConsumed = skip;
            if (stats) stats->detectionErrors++;
            return result;
        }

        LineSpan line = findLine(p, view.safeLen);
        if (line.lineEnd == 0) {
            // No terminator within the maximum length: over-long line or noise
            // after a stray '$' - drop up to the next sentence start
            if (view.safeLen >= MAX_SENTENCE_LENGTH) {
                size_t skip = 1;
                while (skip < view.safeLen && !isSentenceStart(p[skip])) skip++;
                result.bytesConsumed = skip;
                if (stats) stats->detectionErrors++;
            }
            return result;
        }

        // Another sentence start inside the line: what comes before it is a
        // broken sentence (cut off, or noise containing '$') glued to the next
        // one. Drop only that part; the next pass parses the sentence after it.
        // '$' and '!' are reserved in NMEA and never appear inside a field
        for (size_t i = 1; i < line.payloadLen; i++) {
            if (isSentenceStart(p[i])) {
                result.bytesConsumed = i;
                if (stats) stats->detectionErrors++;
                return result;
            }
        }

        if (!isValidSentence(p, line.payloadLen)) {
            result.bytesConsumed = line.lineEnd;
            if (stats) stats->detectionErrors++;
            return result;
        }

        if (config.gnssJammingLed) {
            checkJammingStatus(p, line.payloadLen);
        }

        result.packets = new (std::nothrow) ParsedPacket[1];
        if (!result.packets) {
            return result;
        }
        size_t allocSize = 0;
        uint8_t* data = memPool->allocate(line.lineEnd, allocSize);
        if (!data) {
            delete[] result.packets;
            result.packets = nullptr;
            return result;
        }
        memcpy(data, p, line.lineEnd);

        ParsedPacket& pkt = result.packets[0];
        pkt.data = data;
        pkt.size = line.lineEnd;
        pkt.allocSize = allocSize;
        pkt.pool = memPool;
        pkt.format = DataFormat::FORMAT_RAW;
        pkt.hints.keepWhole = true;
        pkt.hints.canFragment = false;
        pkt.parseTimeMicros = micros();

        result.count = 1;
        result.bytesConsumed = line.lineEnd;

        if (stats) {
            stats->packetsDetected++;
            stats->totalBytes += line.lineEnd;
            stats->updatePacketSize(line.lineEnd);
        }
        return result;
    }

    void reset() override {}
    const char* getName() const override { return "NMEA"; }
    size_t getMinimumBytes() const override { return MIN_SENTENCE_LENGTH; }
};

#endif // NMEA_PARSER_H
