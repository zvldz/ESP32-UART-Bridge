#ifndef NMEA_PARSER_H
#define NMEA_PARSER_H

#include "protocol_parser.h"
#include "packet_memory_pool.h"
#include "packet_sender.h"

// NMEA parser: splits the incoming stream into lines and validates each one as
// an NMEA 0183 sentence. A valid sentence:
//   - Starts with '$' (or '!' for proprietary ProNMEA)
//   - Contains a '*' followed by a two-hex-digit XOR checksum of the payload
//   - Is terminated by CR, LF, or CRLF
//
// Performance: output senders are registered via registerOutput(). When set,
// tryFastProcess() validates and forwards each sentence directly to every sender
// (sendDirect) using a stack/class buffer — zero heap allocation and no queue
// round-trip. If no output is registered, or a line cannot be processed inline,
// the queue-based parse() fallback emits pool-allocated packets.
class NmeaParser : public ProtocolParser {
private:
    static constexpr size_t MAX_SENTENCE_LENGTH = 128;  // NMEA max is 82, be generous

    // Direct output senders (TCP, USB, UART, BT...), set by pipeline via
    // registerOutput(). Each valid sentence is sent to all of them.
    static constexpr size_t MAX_OUTPUTS = 6;
    PacketSender* outputs[MAX_OUTPUTS];
    size_t outputCount;

    // A located line: lineEnd is the index just past the terminator (0 = no
    // complete line yet), payloadLen is the length excluding the terminator.
    struct LineSpan {
        size_t lineEnd;
        size_t payloadLen;
    };

    // Decode a single hex nibble; returns -1 if not a hex digit.
    static int hexValue(uint8_t c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    }

    // Scan a contiguous view once, locating the next line end and its payload
    // length (excluding CR/LF/CRLF). Returns lineEnd == 0 if incomplete.
    LineSpan findLine(const ContiguousView& view) const {
        for (size_t i = 0; i < view.safeLen; i++) {
            uint8_t c = view.ptr[i];
            if (c == '\n') {
                size_t plen = i;
                if (plen > 0 && view.ptr[plen - 1] == '\r') plen--;
                return {i + 1, plen};
            }
            if (c == '\r') {
                size_t plen = i;
                if (i + 1 < view.safeLen && view.ptr[i + 1] == '\n') {
                    return {i + 2, plen};  // CRLF
                }
                return {i + 1, plen};      // standalone CR
            }
        }
        return {0, 0};
    }

    // Validate an NMEA sentence in [data, data+len) (excluding terminator).
    // Single pass: XOR-checksum the payload and locate the '*' separator together.
    bool isValidSentence(const uint8_t* data, size_t len) const {
        if (len < 7) return false;                  // Too short for a valid sentence
        if (data[0] != '$' && data[0] != '!') return false;  // Must be NMEA talker/proprietary start

        uint8_t checksum = 0;
        size_t star = 0;
        for (size_t i = 1; i < len; i++) {
            if (data[i] == '*') { star = i; break; }
            checksum ^= data[i];
        }
        if (star == 0) return false;                // No checksum separator
        if (star + 3 > len) return false;           // Need at least 2 hex digits after '*'

        // Parse the two hex digits after '*'
        uint8_t expected = 0;
        for (size_t i = 0; i < 2; i++) {
            char c = (char)data[star + 1 + i];
            uint8_t val;
            if (c >= '0' && c <= '9') val = c - '0';
            else if (c >= 'A' && c <= 'F') val = c - 'A' + 10;
            else if (c >= 'a' && c <= 'f') val = c - 'a' + 10;
            else return false;                      // Non-hex checksum character
            expected = (expected << 4) | val;
        }

        return checksum == expected;
    }

    // Build a packet from a validated sentence, preferring the shared memory
    // pool and falling back to heap only if the pool is exhausted.
    bool makePacket(ParsedPacket& pkt, const uint8_t* data, size_t size) {
        size_t allocSize = 0;
        pkt.data = PacketMemoryPool::getInstance()->allocate(size, allocSize);
        if (pkt.data) {
            pkt.size = size;
            pkt.allocSize = allocSize;
            pkt.pool = PacketMemoryPool::getInstance();
        } else {
            pkt.data = new uint8_t[size];
            pkt.size = size;
            pkt.allocSize = size;
            pkt.pool = nullptr;
        }
        pkt.format = DataFormat::FORMAT_RAW;
        pkt.hints.keepWhole = true;
        pkt.parseTimeMicros = micros();
        memcpy(pkt.data, data, size);
        return true;
    }

public:
    NmeaParser() : outputs{}, outputCount(0) {
        log_msg(LOG_INFO, "NmeaParser created");
    }

    // Add a destination sender for the direct (fast-path) output.
    // Duplicates and nullptr are ignored.
    void registerOutput(PacketSender* sender) {
        if (!sender) return;
        for (size_t i = 0; i < outputCount; i++) {
            if (outputs[i] == sender) return;
        }
        if (outputCount >= MAX_OUTPUTS) {
            log_msg(LOG_WARNING, "NMEA output %s ignored: max %zu outputs", sender->getName(), MAX_OUTPUTS);
            return;
        }
        outputs[outputCount++] = sender;
        log_msg(LOG_INFO, "NMEA output #%zu: %s", outputCount, sender->getName());
    }

    // True when the direct fast path is usable (an output sender is registered)
    bool hasOutput() const { return outputCount > 0; }

    // Fast path: parse + validate a complete sentence directly from the buffer
    // and send it to the registered output without any heap allocation.
    //
    // Performance: a single pass over the buffered bytes simultaneously locates
    // the line terminator, XOR-checksums the payload, and finds the '*' checksum
    // separator — avoiding a second full scan of the sentence.
    bool tryFastProcess(CircularBuffer* buffer, BridgeContext* ctx) override {
        if (outputCount == 0) return false;  // No direct output registered

        size_t avail = buffer->available();
        if (avail == 0) return false;

        size_t searchLen = std::min(avail, MAX_SENTENCE_LENGTH);
        ContiguousView view = buffer->getContiguousForParser(searchLen);
        if (view.safeLen == 0) return false;

        // Single combined pass:
        const uint8_t* p = view.ptr;
        size_t safe = view.safeLen;

        // Early reject on the mandatory start char before scanning
        if (safe < 2 || (p[0] != '$' && p[0] != '!')) {
            // Not at a sentence start; resync by a single byte (NMEA convention)
            buffer->consume(1);
            if (stats) stats->detectionErrors++;
            return true;
        }

        uint8_t checksum = 0;
        size_t star = 0;
        size_t lineEnd = 0;    // index past terminator
        size_t payloadLen = 0; // payload length excluding terminator

        for (size_t i = 1; i < safe; i++) {
            uint8_t c = p[i];
            if (c == '\n' || c == '\r') {
                payloadLen = i;
                if (c == '\n' && i > 0 && p[i - 1] == '\r') payloadLen--;
                // Include CRLF as a 2-byte terminator
                lineEnd = (c == '\r' && i + 1 < safe && p[i + 1] == '\n') ? (i + 2) : (i + 1);
                break;
            }
            if (star == 0) {
                if (c == '*') {
                    star = i;         // separator found; stop accumulating checksum
                } else {
                    checksum ^= c;    // XOR payload bytes (before '*')
                }
            }
        }

        if (lineEnd == 0) {
            // No complete line yet; if we've hit the max length, drop the
            // buffered bytes (likely garbage / over-long line).
            if (searchLen >= MAX_SENTENCE_LENGTH) {
                buffer->consume(MAX_SENTENCE_LENGTH);
                if (stats) stats->detectionErrors++;
            }
            return true;  // Handled (or waited); don't fall through to parse()
        }

        // Validate checksum: need at least '*HH' within the payload
        if (star != 0 && star + 3 <= payloadLen) {
            int hi = hexValue(p[star + 1]);
            int lo = hexValue(p[star + 2]);
            if (hi >= 0 && lo >= 0 && checksum == (uint8_t)((hi << 4) | lo)) {
                // Valid sentence — forward directly (keeps terminator)
                for (size_t o = 0; o < outputCount; o++) {
                    outputs[o]->sendDirect(p, lineEnd);
                }
                if (stats) {
                    stats->packetsDetected++;
                    stats->totalBytes += lineEnd;
                }
            } else if (stats) {
                stats->detectionErrors++;
            }
        } else if (stats) {
            stats->detectionErrors++;
        }

        buffer->consume(lineEnd);
        return true;
    }

    // Fallback: queue-based parsing with pool-allocated packets (used when no
    // output is registered, e.g. sending through the pipeline's distribute path).
    ParseResult parse(CircularBuffer* buffer, uint32_t currentTime) override {
        ParseResult result;
        result.count = 0;
        result.bytesConsumed = 0;

        size_t avail = buffer->available();
        if (avail == 0) return result;

        size_t searchLen = std::min(avail, MAX_SENTENCE_LENGTH);
        ContiguousView view = buffer->getContiguousForParser(searchLen);

        LineSpan line = findLine(view);
        if (line.lineEnd == 0) {
            if (searchLen >= MAX_SENTENCE_LENGTH) {
                result.bytesConsumed = MAX_SENTENCE_LENGTH;
                if (stats) stats->detectionErrors++;
            }
            return result;
        }

        if (isValidSentence(view.ptr, line.payloadLen)) {
            result.packets = new ParsedPacket[1];
            result.count = 1;
            // Pool-allocated (heap fallback) — no per-sentence new[] fragmentation
            makePacket(result.packets[0], view.ptr, line.lineEnd);

            if (stats) {
                stats->packetsDetected++;
                stats->totalBytes += line.lineEnd;
            }
        } else if (stats) {
            stats->detectionErrors++;
        }

        result.bytesConsumed = line.lineEnd;
        return result;
    }

    void reset() override {}
    const char* getName() const override { return "NMEA"; }
    size_t getMinimumBytes() const override { return 7; }  // Minimum valid sentence length
};

#endif // NMEA_PARSER_H
