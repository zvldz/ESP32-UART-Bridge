#ifndef PROTOCOL_STATS_H
#define PROTOCOL_STATS_H

#include <stdint.h>
#include "../logging.h"

// Protocol detection and processing statistics
struct ProtocolStats {
    // Packet statistics
    uint32_t packetsDetected;       // Successfully detected packets
    uint32_t packetsTransmitted;    // Packets sent through optimized path
    uint32_t detectionErrors;       // Header validation failures
    uint32_t resyncEvents;          // Times detector had to search for next start byte
    uint32_t packetsLostNoMemory;   // Parsed packets dropped because memory ran out

    // Performance metrics
    uint32_t totalBytes;            // Total bytes processed through protocol detector
    uint32_t totalSkippedBytes;     // Total bytes skipped before packet starts (garbage)
    uint32_t partialTransmissions;  // Count of partial packet transmissions
    uint32_t criticalPacketDelaySum; // Sum of delays for averaging
    uint32_t criticalPacketCount;    // Count for averaging
    uint32_t mavftpBlockEvents;      // Times MAVFtp blocked critical packets
    uint32_t minPacketSize;         // Smallest detected packet
    uint32_t maxPacketSize;         // Largest detected packet
    uint32_t avgPacketSize;         // Running average packet size
    uint32_t sizeSamples;           // Sizes folded into avgPacketSize (parsers bump different packet counters)
    
    // Timing statistics
    uint32_t lastPacketTime;        // Timestamp of last detected packet (millis)
    uint32_t packetsPerSecond;      // Current packet rate (updated every second)
    
    // Error tracking
    uint32_t consecutiveErrors;     // Current streak of errors (for future auto-disable)
    uint32_t maxConsecutiveErrors;  // Highest error streak seen
    
    // Private: Rate calculation state
    uint32_t lastRateUpdate;        // Last time rate was calculated
    uint32_t packetsInLastSecond;   // Packets counted in current second
    
    // Constructor
    ProtocolStats() { reset(); }
    
    // Reset all statistics
    void reset() {
        packetsDetected = 0;
        packetsTransmitted = 0;
        detectionErrors = 0;
        resyncEvents = 0;
        packetsLostNoMemory = 0;
        totalBytes = 0;
        totalSkippedBytes = 0;
        partialTransmissions = 0;
        criticalPacketDelaySum = 0;
        criticalPacketCount = 0;
        mavftpBlockEvents = 0;
        minPacketSize = UINT32_MAX;
        maxPacketSize = 0;
        avgPacketSize = 0;
        sizeSamples = 0;
        lastPacketTime = 0;
        packetsPerSecond = 0;
        consecutiveErrors = 0;
        maxConsecutiveErrors = 0;
        lastRateUpdate = 0;
        packetsInLastSecond = 0;
    }
    
    // Update packet size statistics
    // TODO: Current cumulative average gets "stuck" at early values over thousands of packets.
    // For example, if first 1000 packets are 13 bytes (heartbeats), then normal 40-50 byte
    // packets won't noticeably change the average. Consider implementing sliding window
    // average (last N packets) or exponential moving average for more responsive stats.
    void updatePacketSize(uint32_t size) {
        if (size < minPacketSize) minPacketSize = size;
        if (size > maxPacketSize) maxPacketSize = size;

        // Simple running average (see TODO above for improvement ideas)
        // 64-bit intermediate: the product overflows 32 bits after ~86 M packets
        if (sizeSamples == 0) {
            avgPacketSize = size;
        } else {
            avgPacketSize = (uint32_t)(((uint64_t)avgPacketSize * sizeSamples + size) / (sizeSamples + 1));
        }
        if (sizeSamples != UINT32_MAX) sizeSamples++;
    }
    
    // Update packet rate (called periodically)
    void updatePacketRate(uint32_t currentTime) {
        // Don't count here - let onPacketDetected do it
        
        // Handle initialization
        if (lastRateUpdate == 0) {
            lastRateUpdate = currentTime;
            return;
        }
        
        // Handle real millis() overflow (happens every ~49 days)
        // Only consider it overflow if difference is huge (> 40 days)
        if (currentTime < lastRateUpdate && 
            (lastRateUpdate - currentTime) > 3456000000UL) {  // ~40 days in ms
            lastRateUpdate = currentTime;
            packetsInLastSecond = 1;
            return;
        }
        
        // Normal rate update
        if (currentTime - lastRateUpdate >= 1000) {
            packetsPerSecond = packetsInLastSecond;
            packetsInLastSecond = 0;
            lastRateUpdate = currentTime;
        }
    }
    
    // Record successful packet detection
    void onPacketDetected(uint32_t size, uint32_t currentTime) {
        updatePacketSize(size);  // Update size stats BEFORE incrementing counter
        packetsDetected++;
        packetsInLastSecond++;  // Count here instead
        lastPacketTime = currentTime;
        consecutiveErrors = 0;
        updatePacketRate(currentTime);  // Just update rate calculation
    }
    
    // Record packet transmission through optimized path
    void onPacketTransmitted(uint32_t size) {
        packetsTransmitted++;
    }
    
    // Record detection error
    void onDetectionError() {
        detectionErrors++;
        consecutiveErrors++;
        if (consecutiveErrors > maxConsecutiveErrors) {
            maxConsecutiveErrors = consecutiveErrors;
        }
    }
    
    // Record resynchronization event
    void onResyncEvent() {
        resyncEvents++;
    }

    // Record packets dropped because memory ran out
    void onPacketLostNoMemory(uint32_t count) {
        packetsLostNoMemory += count;
    }
};

#endif // PROTOCOL_STATS_H