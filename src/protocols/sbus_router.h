#ifndef SBUS_ROUTER_H
#define SBUS_ROUTER_H

#include "sbus_common.h"
#include "sbus_text.h"
#ifdef SBUS_MAVLINK_SUPPORT
#include "sbus_mavlink.h"
#endif
#include "../types.h"
#include "../logging.h"
#include <stdint.h>
#include <vector>

// SBUS conversion buffer size - must fit TEXT (either RC text format) and MAVLink (64 bytes) if enabled
#ifdef SBUS_MAVLINK_SUPPORT
static constexpr size_t SBUS_OUTPUT_BUFFER_SIZE =
    (SBUS_TEXT_BUFFER_SIZE > SBUS_MAVLINK_BUFFER_SIZE) ? SBUS_TEXT_BUFFER_SIZE : SBUS_MAVLINK_BUFFER_SIZE;
#else
static constexpr size_t SBUS_OUTPUT_BUFFER_SIZE = SBUS_TEXT_BUFFER_SIZE;
#endif

// Forward declarations
class PacketSender;

// Source identifiers
enum SbusSourceType {
    SBUS_SOURCE_DEVICE1 = 0, // Device1 SBUS input (GPIO4)
    SBUS_SOURCE_DEVICE2 = 1, // Device2 SBUS input (GPIO8)
    SBUS_SOURCE_DEVICE3 = 2, // Device3 SBUS input (GPIO6/7)
    SBUS_SOURCE_UDP = 3,     // UDP/WiFi from network (Device4)
    SBUS_SOURCE_NONE = 4     // No source/invalid
};

class SbusRouter {
public:
    // State machine (must be public for Web API)
    enum State { OK = 0, HOLD = 1, FAILSAFE = 2 };

    // Mode control (must be public for Web API)
    enum Mode { MODE_AUTO = 0, MODE_MANUAL = 1 };

private:
    // Minimal state per source
    struct SourceState {
        bool hasData;
        uint32_t lastFrameTime;
        uint32_t framesReceived;
        bool hasFailsafe;        // Source reported failsafe

        // Simple valid/stale check (no complex quality)
        bool isValid() const {
            if (!hasData) return false;
            uint32_t age = millis() - lastFrameTime;
            return (age < 100);  // Valid if < 100ms old
        }
    };

    SourceState sources[4];      // DEVICE1, DEVICE2, DEVICE3, UDP
    uint8_t activeSource;        // Current active source
    uint8_t lastValidFrame[25];  // Last valid frame for repeating

    // Auto-failover config
    uint8_t priorities[4];       // Source priorities for auto mode
    uint32_t switchDelayMs;      // Delay before switching sources

    bool timingKeeperEnabled;
    uint32_t udpSourceTimeoutMs;  // Configurable timeout for UDP source

    // Statistics
    uint32_t framesRouted;
    uint32_t framesRepeated;
    uint32_t sourceSwitches;

    // Singleton pattern
    static SbusRouter* instance;
    SbusRouter();  // Private constructor

    // Delete copy constructor and assignment
    SbusRouter(const SbusRouter&) = delete;
    SbusRouter& operator=(const SbusRouter&) = delete;

    // Output registration (unified - can be UART, UDP, USB senders)
    std::vector<PacketSender*> outputs;

    // Source configuration
    bool sourceConfigured[4] = {false, false, false, false};

    // Mode control
    Mode currentMode = MODE_AUTO;
    State currentState = State::OK;

    // Anti-flapping
    uint8_t previousSourceId = SBUS_SOURCE_NONE;
    uint32_t lastSwitchMs = 0;

    // Recovery from failsafe
    uint8_t recoveryFrameCount = 0;

    // Timing keeper
    uint32_t lastRepeatMs = 0;

    // Lazy-allocated conversion buffer (for TEXT/MAVLink output)
    char* convertBuffer = nullptr;

    // Text line format of the SBUS text outputs (RcTextFormat), set from config at boot
    uint8_t rcTextFormat = RC_TEXT_ESP_BRIDGE;

public:
    // Singleton accessor
    static SbusRouter* getInstance() {
        if (!instance) {
            instance = new SbusRouter();
        }
        return instance;
    }

    // Existing instance or nullptr (does not create the router)
    static SbusRouter* peekInstance() { return instance; }

    // Pre-allocate conversion buffer (call during sender init)
    void allocateConvertBuffer() {
        if (!convertBuffer) {
            convertBuffer = new char[SBUS_OUTPUT_BUFFER_SIZE];
            log_msg(LOG_DEBUG, "SbusRouter: allocated convert buffer (%d bytes)", SBUS_OUTPUT_BUFFER_SIZE);
        }
    }

    // Get conversion buffer
    char* getConvertBuffer() {
        return convertBuffer;
    }

    // Text line format for SBUS text outputs
    void setRcTextFormat(uint8_t format) { rcTextFormat = format; }
    uint8_t getRcTextFormat() const { return rcTextFormat; }

    // Fast routing without parsing channels
    bool routeFrame(const uint8_t* frame, uint8_t sourceId);

    // Output registration (unified interface for all sender types)
    void registerOutput(PacketSender* sender);

    // Source registration with priority
    void registerSource(uint8_t sourceId, uint8_t priority);

    // Mode control
    void setMode(Mode mode) { currentMode = mode; }
    Mode getMode() const { return currentMode; }

    // Manual source control
    void setManualSource(uint8_t source) {
        if (source >= 4) {
            log_msg(LOG_ERROR, "Invalid manual source: %d", source);
            return;
        }
        currentMode = MODE_MANUAL;
        activeSource = source;
        log_msg(LOG_INFO, "Manual source set to %d", source);
    }

    // Timing keeper control
    void setTimingKeeper(bool enabled) {
        timingKeeperEnabled = enabled;
    }

    // UDP source timeout configuration
    void setUdpSourceTimeout(uint32_t timeoutMs) {
        udpSourceTimeoutMs = timeoutMs;
    }

    // Active source query
    uint8_t getActiveSource() const {
        return activeSource;
    }

    // State queries for Web UI
    bool isSourceConfigured(uint8_t sourceId) const {
        return (sourceId < 4) ? sourceConfigured[sourceId] : false;
    }
    uint8_t getSourceQuality(uint8_t sourceId) const;
    uint8_t getSourcePriority(uint8_t sourceId) const;
    State getState() const { return currentState; }

    // Source state queries for Web UI
    bool getSourceHasData(uint8_t sourceId) const {
        return (sourceId < 4) ? sources[sourceId].hasData : false;
    }
    bool getSourceIsValid(uint8_t sourceId) const {
        return (sourceId < 4) ? sources[sourceId].isValid() : false;
    }
    bool getSourceHasFailsafe(uint8_t sourceId) const {
        return (sourceId < 4) ? sources[sourceId].hasFailsafe : false;
    }
    uint32_t getSourceFramesReceived(uint8_t sourceId) const {
        return (sourceId < 4) ? sources[sourceId].framesReceived : 0;
    }

    // Statistics
    uint32_t getFramesRouted() const { return framesRouted; }
    uint32_t getRepeatedFrames() const { return framesRepeated; }

    // Timing keeper tick (called from TaskScheduler)
    void tick();

    // Write to all registered outputs
    void writeToOutputs(const uint8_t* frame);

    // Source selection
    uint8_t selectBestSource();

    // Failsafe state management
    // frameArrived=false (periodic tick): only degradation is evaluated, the
    // recovery frame count advances on real frames
    void updateFailsafeState(bool frameArrived = true);
};

#endif