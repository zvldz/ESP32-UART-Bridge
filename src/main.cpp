#include <Arduino.h>
#include <Preferences.h>
#include <LittleFS.h>
#include "defines.h"
#include "types.h"
#include "device_stats.h"
#include "logging.h"
#include "config.h"
#include "leds.h"
#include "web/web_interface.h"
#include "uart/uartbridge.h"
#include "crashlog.h"
#include "usb/usb_interface.h"
#include "diagnostics.h"
#include "heap_report.h"
#include "uart_commands.h"
#include "system_utils.h"
#include "scheduler_tasks.h"
#include "device_init.h"
#include "wifi/wifi_manager.h"
#include "uart/uart_interface.h"
#if defined(BOARD_MINIKIT_ESP32)
#include "quick_reset.h"
#endif

#if defined(MINIKIT_BT_ENABLED)
#include "bluetooth/bluetooth_spp.h"
#endif
#if defined(BLE_ENABLED)
#include "bluetooth/bluetooth_ble.h"
#endif
#include "uart/uart_dma.h"
#include "protocols/udp_sender.h"
#include "protocols/tcp_nmea_sender.h"
#include "circular_buffer.h"
#include <AsyncUDP.h>

// Global objects
Config config;
SystemState systemState = {0};
BridgeMode bridgeMode = BRIDGE_STANDALONE;
Preferences preferences;

// UART serial objects - always DMA
static UartDMA* uartBridgeSerialDMA = nullptr;
UartInterface* uartBridgeSerial = nullptr;

// Global USB mode variable
UsbMode usbMode = USB_MODE_DEVICE;

// Task handles
TaskHandle_t uartBridgeTaskHandle = NULL;

// Task stacks. MiniKit (no PSRAM): the free stack logged every 10 s showed
// ~2 KB used by loop() and ~3 KB by the bridge task (MAVLink parameter
// download), so both keep ~3 KB of margin and the rest goes to the heap
#if defined(BOARD_MINIKIT_ESP32)
SET_LOOP_TASK_STACK_SIZE(6 * 1024);
static constexpr uint32_t BRIDGE_TASK_STACK = 6 * 1024;
#else
static constexpr uint32_t BRIDGE_TASK_STACK = 10 * 1024;
#endif

// USB interface
UsbInterface* usbInterface = NULL;

// UDP transport for Device4
AsyncUDP* udpTransport = nullptr;
// Device 4 network input (UDP datagrams or NMEA TCP client data), filled by the
// network callbacks and moved to the pipeline by the bridge task
CircularBuffer* udpRxBuffer = nullptr;

// NMEA TCP server for Device4 (its sender lives in the protocol pipeline)
AsyncServer* g_nmeaTcpServer = nullptr;
extern TcpNmeaSender* g_tcpNmeaSender;

// Mutexes for thread safety
SemaphoreHandle_t logMutex = NULL;

// Function declarations
void initPins();
void detectWiFiMode();
void initStandaloneMode();
void initNetworkMode();
void bootButtonISR();
void createMutexes();
void createTasks();
void handleButtonInput();

// Helper functions for device role names
const char* getDevice2RoleName(uint8_t role);
const char* getDevice3RoleName(uint8_t role);

// WiFi Manager callbacks
void on_wifi_connected();
void on_wifi_disconnected();


// FIRST thing - disable brownout using constructor attribute
void disableBrownout() __attribute__((constructor));

//================================================================
// MAIN ARDUINO FUNCTIONS
//================================================================

// Flash storage is unusable even after a format attempt: config and crash logs
// cannot be persisted, so the bridge must not run on defaults. Stop visibly (error
// log + red fault blink via loop()) instead of idling silently. No retry-reboot:
// every boot would re-run the format on an already failing flash.
static void haltFlashDegraded() {
    log_msg(LOG_ERROR, "Flash storage degraded: LittleFS unusable, device halted");
    leds_init();
    led_set_mode(LED_MODE_SAFE_MODE);
}

// Boot progress markers: direct UART0 output in DEBUG builds (bring-up and
// simulator runs), compiled out otherwise
#ifdef DEBUG
#define BOOT_MARK(...) forceSerialLog(__VA_ARGS__)
#else
#define BOOT_MARK(...) ((void)0)
#endif

void setup() {
    BOOT_MARK("setup() start");

    // Disable USB Serial/JTAG peripheral interrupts
    disableUsbJtagInterrupts();

    // Print boot info
    printBootInfo();

#if defined(BOARD_MINIKIT_ESP32)
    // Quick Reset Detection - must be very early!
    // Detects 3 quick resets to enter network mode (replaces triple-click on BOOT button)
    quickResetInit();
#endif

    // Initialize configuration
    config_init(&config);

    // Initialize device statistics
    initDeviceStatistics();

    // Clear bootloader messages
    clearBootloaderSerialBuffer();

    // Create mutexes FIRST!
    createMutexes();

    // NOW initialize logging
    logging_init();
    heapCheckpoint("boot + logging");

    // Build time tells apart two images with the same version string
    log_msg(LOG_INFO, "%s v%s starting (built %s %s)", config.device_name.c_str(),
            config.device_version.c_str(), __DATE__, __TIME__);

    // Initialize filesystem
    log_msg(LOG_INFO, "Initializing LittleFS...");


    if (!LittleFS.begin()) {
        log_msg(LOG_WARNING, "LittleFS mount failed, formatting...");
        if (LittleFS.format()) {
            log_msg(LOG_INFO, "LittleFS formatted successfully");
            if (LittleFS.begin()) {
                log_msg(LOG_INFO, "LittleFS mounted after format");
            } else {
                log_msg(LOG_ERROR, "LittleFS mount failed even after format");
                haltFlashDegraded();
                return;
            }
        } else {
            log_msg(LOG_ERROR, "LittleFS format failed");
            haltFlashDegraded();
            return;
        }
    } else {
        log_msg(LOG_INFO, "LittleFS mounted successfully");
    }

    // Check for crash and log if needed (MUST be early, before most initialization)
    crashlog_check_and_save();

    // Load configuration from file (this may override defaults including usb_mode)
    log_msg(LOG_INFO, "Loading configuration...");
    config_load(&config);
    log_msg(LOG_INFO, "Configuration loaded");
    UartCommands::init();
    heapCheckpoint("LittleFS + config");
    BOOT_MARK("config loaded: D1=%d D2=%d D3=%d D4=%d wifi_mode=%d ap_mode=%d",
              config.device1.role, config.device2.role, config.device3.role,
              config.device4.role, config.wifi_mode, config.wifi_ap_mode);

    // Free UDP log buffer if Device 4 is not in logger role
    // Buffer was allocated at startup to capture early logs before config was loaded
    // Now we know the actual role, so we can free memory if logger is not needed
    logging_free_udp_if_unused();

#if defined(BOARD_MINIKIT_ESP32)
    // Update uptime early - after config load (~500ms from boot)
    quickResetUpdateUptime();
#endif

    // Validate SBUS configuration (block incompatible combinations)
    // Note: D1_SBUS_IN + D2_USB is allowed (raw SBUS passthrough for debugging)
    // Note: D1_SBUS_IN + D2_USB_SBUS_TEXT is the recommended combination
    if (config.device1.role == D1_SBUS_IN) {
        // Block D1_SBUS_IN + UART Bridge roles (SBUS→UART conversion not implemented)
        if (config.device2.role == D2_UART2 || config.device3.role == D3_UART3_BRIDGE) {
            log_msg(LOG_ERROR, "Configuration error: SBUS→UART conversion not implemented");
            log_msg(LOG_INFO, "Use SBUS_OUT roles for native SBUS transmission");
            // Reset problematic devices
            if (config.device2.role == D2_UART2) config.device2.role = D2_NONE;
            if (config.device3.role == D3_UART3_BRIDGE) config.device3.role = D3_NONE;
            config_save(&config);
        }
    }

    // Auto-detect protocol optimization based on device roles
    bool hasCRSFDevice = (config.device1.role == D1_CRSF_IN);
    bool hasSBUSDevice = (config.device1.role == D1_SBUS_IN ||
                         config.device2.role == D2_SBUS_IN || config.device2.role == D2_SBUS_OUT ||
                         config.device2.role == D2_USB_SBUS_TEXT ||
                         config.device3.role == D3_SBUS_IN || config.device3.role == D3_SBUS_OUT);

    if (hasCRSFDevice) {
        if (config.protocolOptimization != PROTOCOL_CRSF) {
            config.protocolOptimization = PROTOCOL_CRSF;
            log_msg(LOG_INFO, "Auto-detected CRSF device, forcing protocol optimization to CRSF");
            config_save(&config);
        }
    } else if (hasSBUSDevice) {
        if (config.protocolOptimization != PROTOCOL_SBUS) {
            config.protocolOptimization = PROTOCOL_SBUS;
            log_msg(LOG_INFO, "Auto-detected SBUS devices, forcing protocol optimization to SBUS");
            config_save(&config);
        }
    } else if (config.device4.role == D4_NMEA_TCP) {
        if (config.protocolOptimization != PROTOCOL_NMEA) {
            config.protocolOptimization = PROTOCOL_NMEA;
            log_msg(LOG_INFO, "NMEA TCP server role, forcing protocol optimization to NMEA");
            config_save(&config);
        }
    } else {
        if (config.protocolOptimization == PROTOCOL_SBUS || config.protocolOptimization == PROTOCOL_CRSF) {
            config.protocolOptimization = PROTOCOL_NONE;
            log_msg(LOG_INFO, "No SBUS/CRSF devices found, resetting protocol optimization to None");
            config_save(&config);
        }
    }

    // Update global usbMode after loading config
    usbMode = config.usb_mode;

    // Initialize devices based on configuration
    initDevices();
    heapCheckpoint("devices");

    // Initialize hardware
    log_msg(LOG_INFO, "Initializing pins...");
    initPins();
    leds_init();
    log_msg(LOG_INFO, "Hardware initialized");
    heapCheckpoint("pins + LEDs");

#if defined(BOARD_MINIKIT_ESP32)
    // Update uptime after LED init (user sees LED = can press RESET)
    quickResetUpdateUptime();
#endif

    // Detect WiFi mode - quick reset check happens here
    log_msg(LOG_INFO, "Detecting WiFi mode...");
    detectWiFiMode();
    log_msg(LOG_INFO, "WiFi mode: %s", bridgeMode == BRIDGE_STANDALONE ? "Disabled" : "Enabled");
    BOOT_MARK("bridge mode: %s", bridgeMode == BRIDGE_STANDALONE ? "standalone" : "network");

#if defined(MINIKIT_BT_ENABLED)
    // Initialize Bluetooth SPP AFTER mode detection
    // Quick reset = temp AP mode, BT skipped to save RAM for WiFi
    initDevice5Bluetooth();
#endif

#if defined(BLE_ENABLED)
    initDevice5BLE();
#endif
#if defined(MINIKIT_BT_ENABLED) || defined(BLE_ENABLED)
    heapCheckpoint("Bluetooth");
#endif

    // Initialize TaskScheduler
    initializeScheduler();
    heapCheckpoint("scheduler");

    // Mode-specific initialization
    if (bridgeMode == BRIDGE_STANDALONE) {
        log_msg(LOG_INFO, "Starting standalone mode - UART bridge active");
        initStandaloneMode();
        // Enable mode-specific tasks
        enableStandaloneTasks();
    } else if (bridgeMode == BRIDGE_NET) {
        log_msg(LOG_INFO, "Starting network mode...");
        log_msg(LOG_INFO, "Purple LED will stay ON during network mode");
        initNetworkMode();
        // Enable mode-specific tasks: network tasks (DNS, WiFi timeout, UDP logger...)
        // only make sense when the network came up; after a WiFi init failure the
        // bridge runs with the standalone task set
        if (systemState.networkActive) {
            enableNetworkTasks(systemState.isTemporaryNetwork);
        } else {
            enableStandaloneTasks();
        }
    }
    BOOT_MARK("mode init done (network active: %d)", (int)systemState.networkActive);

    // Create FreeRTOS tasks
    createTasks();
    heapCheckpoint("tasks");

#if defined(MINIKIT_BT_ENABLED)
    // Log BT status after network is up (so it appears in UDP logs)
    if (bluetoothSPP) {
        log_msg(LOG_INFO, "Bluetooth SPP active: %s", bluetoothSPP->getName());
    } else if (config.device5_config.role != D5_NONE) {
        log_msg(LOG_ERROR, "Bluetooth SPP failed to initialize");
    }
#endif
#if defined(BLE_ENABLED)
    // Log BLE status after network is up
    if (bluetoothBLE) {
        log_msg(LOG_INFO, "BLE active: %s", bluetoothBLE->getName());
    } else if (config.device5_config.role != D5_NONE) {
        log_msg(LOG_ERROR, "BLE failed to initialize");
    }
#endif

    log_msg(LOG_INFO, "Setup complete!");
    BOOT_MARK("setup() complete");

#if defined(BOARD_MINIKIT_ESP32)
    // Write initial uptime so quick reset detection works immediately
    // (loop() may not run if user presses RESET right after setup)
    quickResetUpdateUptime();
#endif
}

void loop() {
#if defined(BOARD_MINIKIT_ESP32)
    // Update NVS uptime for quick reset detection
    static unsigned long lastNvsUpdate = 0;
    if (millis() - lastNvsUpdate > 100) {
        quickResetUpdateUptime();
        lastNvsUpdate = millis();
    }
#endif

#if defined(MINIKIT_BT_ENABLED)
    // Track Bluetooth SPP connection status for LED indication
    static bool lastBtConnected = false;
    bool btConnected = (bluetoothSPP != nullptr && bluetoothSPP->isConnected());
    if (btConnected != lastBtConnected) {
        if (btConnected) {
            led_set_mode(LED_MODE_BT_CONNECTED);
        } else if (bridgeMode == BRIDGE_STANDALONE) {
            led_set_mode(LED_MODE_DATA_FLASH);
        }
        lastBtConnected = btConnected;
    }
#endif
#if defined(BLE_ENABLED)
    // Track BLE connection status for LED indication
    static bool lastBleConnected = false;
    bool bleConnected = (bluetoothBLE != nullptr && bluetoothBLE->isConnected());
    if (bleConnected != lastBleConnected) {
        // Use led_set_ble_active() to coordinate with WiFi state
        led_set_ble_active(bleConnected);
        lastBleConnected = bleConnected;
    }
#endif

    // Process LED updates from main thread - MUST be first
    led_process_updates();

    // Process WiFi Manager in network mode
    if (bridgeMode == BRIDGE_NET) {
        wifiProcess();
    }

    // Handle all button interactions
    handleButtonInput();

    // Execute all scheduled tasks
    taskScheduler.execute();

    // Device 1 commands flagged after_connect, once the device sends data
    UartCommands::process();

    heapCheckpointLate();

    // Small delay to prevent watchdog issues
    vTaskDelay(pdMS_TO_TICKS(10));
}

//================================================================
// INITIALIZATION FUNCTIONS
//================================================================

void initPins() {
    if (BOOT_BUTTON_PIN >= 0) {
        pinMode(BOOT_BUTTON_PIN, INPUT_PULLUP);
        attachInterrupt(digitalPinToInterrupt(BOOT_BUTTON_PIN), bootButtonISR, FALLING);
        log_msg(LOG_DEBUG, "BOOT button configured on GPIO%d", BOOT_BUTTON_PIN);
    } else {
        log_msg(LOG_DEBUG, "No BOOT button (using quick reset detection)");
    }
}

void detectWiFiMode() {
#if defined(BOARD_MINIKIT_ESP32)
    // MiniKit: quick reset ALWAYS forces temporary AP mode
    // (no BOOT button means no other way to regain access if Client mode fails)
    if (quickResetDetected()) {
        log_msg(LOG_INFO, "Quick reset detected - forcing temporary AP mode");
        bridgeMode = BRIDGE_NET;
        systemState.isTemporaryNetwork = true;
        systemState.tempForceApMode = true;
        return;
    }
#endif

#if defined(MINIKIT_BT_ENABLED)
    // MiniKit: WiFi and BT are mutually exclusive (no PSRAM = OOM)
    // If BT is enabled, skip network mode entirely (BT-only operation)
    if (config.device5_config.role != D5_NONE) {
        log_msg(LOG_INFO, "Bluetooth enabled - skipping WiFi (mutual exclusion)");
        bridgeMode = BRIDGE_STANDALONE;
        return;
    }
#endif

    // Check for temporary network mode flag in preferences
    preferences.begin("uartbridge", false);
    bool tempNetworkRequested = preferences.getBool("temp_net", false);
    String tempNetworkMode = preferences.getString("temp_net_mode", "AP");  // Max 15 chars!
    preferences.end();

    if (tempNetworkRequested) {
        log_msg(LOG_INFO, "Temporary network mode requested via preferences: %s", tempNetworkMode.c_str());
        // Clear the flags
        preferences.begin("uartbridge", false);
        preferences.remove("temp_net");
        preferences.remove("temp_net_mode");  // Max 15 chars!
        preferences.end();

        bridgeMode = BRIDGE_NET;
        systemState.isTemporaryNetwork = true;

        // Temporarily override WiFi mode for this session only
        if (tempNetworkMode == "CLIENT") {
            log_msg(LOG_INFO, "Temporary override: using Client mode");
            // Will use config.wifi_mode (CLIENT) as saved
        } else {
            log_msg(LOG_INFO, "Temporary override: forcing AP mode");
            // Need to temporarily force AP mode - will handle in initNetworkMode()
            systemState.tempForceApMode = true;
        }
        return;
    }

    // Check for WiFi AP mode at boot
    if (config.wifi_ap_mode == WIFI_AP_ALWAYS_ON) {
        log_msg(LOG_INFO, "WiFi AP Always On - entering network mode");
        bridgeMode = BRIDGE_NET;
        systemState.isTemporaryNetwork = false;  // No timeout
        return;
    }
    if (config.wifi_ap_mode == WIFI_AP_TEMPORARY) {
        log_msg(LOG_INFO, "WiFi AP Temporary - entering network mode with auto-disable");
        bridgeMode = BRIDGE_NET;
        systemState.isTemporaryNetwork = true;  // Will auto-disable after timeout
        return;
    }
    // WIFI_AP_DISABLED - continue to check for button clicks

    log_msg(LOG_DEBUG, "Click count at startup: %d", systemState.clickCount);

    // Note: On ESP32-S3, holding BOOT (GPIO0) during power-on will enter bootloader mode
    // and this code won't run at all.

    // Check for triple click (network mode)
    // NOTE: clickCount is only incremented by handleButtonInput(), which runs from
    // loop() — i.e. after setup(), so it is always 0 here and this boot-time check
    // (and the 500ms wait) cannot fire. The working triple-click path is in
    // handleButtonInput(): a preferences flag + ESP.restart(), consumed above as
    // tempNetworkRequested. Boards without a BOOT button (MiniKit) use quick_reset
    // instead. The purpose of this block is unclear (inherited code, original
    // intent not documented — possibly a safeguard); left untouched deliberately.
    // Only wait if at least one click detected (skip 500ms delay on normal boot)
    if (BOOT_BUTTON_PIN >= 0 && systemState.clickCount > 0) {
        log_msg(LOG_DEBUG, "Waiting for potential clicks...");
        vTaskDelay(pdMS_TO_TICKS(500));  // Wait for possible triple-click
        log_msg(LOG_DEBUG, "Final click count: %d", systemState.clickCount);
    }

    if (systemState.clickCount >= WIFI_ACTIVATION_CLICKS) {
        log_msg(LOG_INFO, "Triple click detected - entering network mode");
        bridgeMode = BRIDGE_NET;
        systemState.isTemporaryNetwork = true;  // Setup AP is temporary
        systemState.clickCount = 0;
        return;
    }

    log_msg(LOG_INFO, "Entering standalone mode");
    bridgeMode = BRIDGE_STANDALONE;
}

// Common initialization for both Standalone and Network modes
void initCommonDevices() {
    // Set global USB mode based on configuration
    usbMode = config.usb_mode;

    // Initialize UART DMA - always use DMA implementation
    if (!uartBridgeSerialDMA) {
        if (config.device1.role == D1_SBUS_IN || config.device1.role == D1_CRSF_IN) {
            // CRITICAL: Special DMA configuration for SBUS/CRSF (RX-only input)
            UartDMA::DmaConfig dmaCfg = {
                .useEventTask = false,     // Polling mode for SBUS/CRSF
                .dmaRxBufSize = 512,       // Minimal RX buffer
                .dmaTxBufSize = 0,         // NO TX BUFFER - critical for memory saving!
                .ringBufSize = 1024,       // Small ring buffer
                .eventTaskPriority = 0,    // Not used in polling mode
                .eventQueueSize = 10       // Minimal queue
            };

            uartBridgeSerialDMA = new UartDMA(UART_NUM_1, dmaCfg);
            uartBridgeSerial = uartBridgeSerialDMA;

            const char* modeName = (config.device1.role == D1_SBUS_IN) ? "SBUS_IN" : "CRSF_IN";
            log_msg(LOG_INFO, "Device1 %s: Special DMA config (no TX, minimal buffers)", modeName);
        } else {
            // Normal DMA configuration for UART bridge
            UartDMA::DmaConfig dmaCfg = UartDMA::getDefaultDmaConfig();
            uartBridgeSerialDMA = new UartDMA(UART_NUM_1, dmaCfg);
            uartBridgeSerial = uartBridgeSerialDMA;
            log_msg(LOG_INFO, "UART DMA interface created");
        }
    }

    // Create USB interface based on configuration (only if Device 2 uses USB)
    if (config.device2.role == D2_USB || config.device2.role == D2_USB_SBUS_TEXT ||
        config.device2.role == D2_USB_CRSF_TEXT || config.device2.role == D2_USB_CRSF_BRIDGE ||
        config.device2.role == D2_USB_LOG) {

        // USB Logger/CRSF always uses Device mode (no Host mode for text/binary output)
        if (config.device2.role == D2_USB_LOG || config.device2.role == D2_USB_CRSF_TEXT ||
            config.device2.role == D2_USB_CRSF_BRIDGE) {
            const char* usbReason = (config.device2.role == D2_USB_LOG) ? "logging" : "CRSF bridge";
            log_msg(LOG_INFO, "Creating USB Device interface for %s", usbReason);
            usbInterface = createUsbDevice(config.baudrate);
        } else {
            switch(config.usb_mode) {
#if !defined(BOARD_MINIKIT_ESP32)
                case USB_MODE_HOST:
                    log_msg(LOG_INFO, "Creating USB Host interface");
                    releaseUsbSerialJtag();  // Serial/JTAG kept the USB pad up during boot
                    usbInterface = createUsbHost(config.baudrate);
                    break;
#endif
                case USB_MODE_DEVICE:
                default:
                    log_msg(LOG_INFO, "Creating USB Device interface");
                    usbInterface = createUsbDevice(config.baudrate);
                    break;
            }
        }

        if (usbInterface) {
            usbInterface->init();
            log_msg(LOG_INFO, "USB interface initialized");

            // Initialize USB logging if in logger mode
            if (config.device2.role == D2_USB_LOG) {
                logging_init_usb(usbInterface);
            }
        } else {
            log_msg(LOG_ERROR, "Failed to create USB interface");
        }
    } else {
        log_msg(LOG_INFO, "Device 2 is not configured for USB, skipping USB initialization");
    }

    // Initialize UART bridge
    initMainUART(uartBridgeSerial, &config, usbInterface);
}

void initStandaloneMode() {
    // Set LED mode for data flash explicitly
    led_set_mode(LED_MODE_DATA_FLASH);

    // Ensure network is not active in standalone mode
    systemState.networkActive = false;

    // Initialize common devices (UART DMA, USB, Device1)
    initCommonDevices();
    heapCheckpoint("bridge devices");

    log_msg(LOG_INFO, "UART Bridge ready - transparent forwarding active");
}

void initNetworkMode() {
    BOOT_MARK("WiFi init start (wifi_mode=%d)", config.wifi_mode);

    // Initialize WiFi Manager
    esp_err_t ret = wifiInit();
    BOOT_MARK("WiFi init result: %d", (int)ret);

    if (ret != ESP_OK) {
        // The network stack is not usable (e.g. heap below the WiFi floor, or the
        // failure counter tripped): skip everything that needs it (WiFi start, UDP
        // transport, web server) but still bring the bridge devices up — the bridge
        // itself must not depend on WiFi. networkActive stays false, which also
        // makes setup() enable the standalone task set instead of the network one.
        if (config.device4.role != D4_NONE) {
            // Device 4 needs the network: flag it and signal on the LED
            log_msg(LOG_ERROR, "Failed to init WiFi, entering safe mode (bridge runs without network)");
            systemState.wifiSafeMode = true;
            led_set_mode(LED_MODE_SAFE_MODE);
        } else {
            log_msg(LOG_WARNING, "WiFi init failed, but Device 4 disabled - continuing without network");
        }
        initCommonDevices();
        return;
    }

    // Start WiFi in appropriate mode
    if (systemState.tempForceApMode) {
        log_msg(LOG_INFO, "Starting temporary WiFi AP mode (forced by triple click)");
        wifiStartAP(config.ssid, config.password);
        led_set_wifi_mode(LED_MODE_WIFI_ON);
        systemState.tempForceApMode = false;
    } else if (config.wifi_mode == BRIDGE_WIFI_MODE_CLIENT) {
        log_msg(LOG_INFO, "Starting WiFi Client mode");
        wifiStartClient();
    } else {
        log_msg(LOG_INFO, "Starting WiFi AP mode");
        wifiStartAP(config.ssid, config.password);
        led_set_wifi_mode(LED_MODE_WIFI_ON);
    }

    // Set network as active
    systemState.networkActive = true;
    heapCheckpoint("WiFi");

    // Initialize common devices (UART DMA, USB, Device1)
    initCommonDevices();
    heapCheckpoint("bridge devices");

    // Initialize UDP transport for Device4
    if (config.device4.role == D4_NETWORK_BRIDGE ||
        config.device4.role == D4_LOG_NETWORK ||
        config.device4.role == D4_SBUS_UDP_TX ||
        config.device4.role == D4_SBUS_UDP_RX ||
        config.device4.role == D4_CRSF_TEXT) {

        udpTransport = new AsyncUDP();

        if (udpTransport) {
            // Create UDP RX buffer for Bridge and SBUS RX modes
            if (config.device4.role == D4_NETWORK_BRIDGE ||
                config.device4.role == D4_SBUS_UDP_RX) {

                udpRxBuffer = new CircularBuffer();
                udpRxBuffer->init(4096);

                // Setup UDP listener
                if (!udpTransport->listen(config.device4_config.port)) {
                    log_msg(LOG_ERROR, "Failed to listen on UDP port %d", config.device4_config.port);
                } else {
                    log_msg(LOG_INFO, "UDP listening on port %d with 4KB buffer", config.device4_config.port);

                    // Setup callback based on role and protocol
                    if (config.device4.role == D4_SBUS_UDP_RX || config.protocolOptimization == PROTOCOL_SBUS) {
                        // SBUS mode - filter for valid SBUS frames only
                        udpTransport->onPacket([](AsyncUDPPacket packet) {
                            if (udpRxBuffer) {
                                size_t len = packet.length();

                                if (len == 25) {
                                    // Single frame - validate
                                    if (packet.data()[0] == 0x0F) {
                                        udpRxBuffer->write(packet.data(), 25);
                                        g_deviceStats.device4.rxPackets.fetch_add(1, std::memory_order_relaxed);
                                    }
                                } else if (len == 75) {
                                    // Three frames batched (3x25) - validate all
                                    if (packet.data()[0] == 0x0F && packet.data()[25] == 0x0F && packet.data()[50] == 0x0F) {
                                        udpRxBuffer->write(packet.data(), 75);
                                        g_deviceStats.device4.rxPackets.fetch_add(3, std::memory_order_relaxed);
                                    }
                                } else if (len == 50) {
                                    // Two frames - validate both
                                    if (packet.data()[0] == 0x0F && packet.data()[25] == 0x0F) {
                                        udpRxBuffer->write(packet.data(), 50);
                                        g_deviceStats.device4.rxPackets.fetch_add(2, std::memory_order_relaxed);
                                    }
                                }
                                // Ignore other sizes in SBUS mode
                            }
                        });
                        log_msg(LOG_INFO, "UDP callback configured for SBUS protocol (filtering enabled)");
                    } else {
                        // RAW/MAVLink mode - accept all packets
                        udpTransport->onPacket([](AsyncUDPPacket packet) {
                            if (udpRxBuffer) {
                                udpRxBuffer->write(packet.data(), packet.length());
                                g_deviceStats.device4.rxPackets.fetch_add(1, std::memory_order_relaxed);
                            }
                        });
                        log_msg(LOG_INFO, "UDP callback configured for RAW/MAVLink protocol (no filtering)");
                    }
                }
            } else {
                // Logger or SBUS TX mode - TX only
                log_msg(LOG_INFO, "UDP transport created for TX only mode");
            }
        } else {
            log_msg(LOG_ERROR, "Failed to create UDP transport");
        }
    }

    // NMEA TCP server for Device4: every client gets the NMEA sentences from
    // Device 1. Clients are owned here: deleted in their disconnect callback
    // after the sender has dropped them
    if (config.device4.role == D4_NMEA_TCP) {
        // Data from the clients (commands, RTCM corrections) goes to Device 1
        udpRxBuffer = new (std::nothrow) CircularBuffer();
        if (udpRxBuffer) {
            udpRxBuffer->init(4096);
        }
        g_nmeaTcpServer = new (std::nothrow) AsyncServer(config.device4_config.port);
        if (g_nmeaTcpServer) {
            g_nmeaTcpServer->onClient([](void* arg, AsyncClient* client) {
                if (!client) return;
                client->onDisconnect([](void* cbArg, AsyncClient* c) {
                    if (g_tcpNmeaSender) g_tcpNmeaSender->removeClient(c);
                    delete c;
                });
                client->onError([](void* cbArg, AsyncClient* c, int8_t error) {
                    // A disconnect callback follows and frees the client
                    if (g_tcpNmeaSender) g_tcpNmeaSender->removeClient(c);
                });
                // Sent data not acknowledged for 10 s: the client is gone without
                // closing (out of range, WiFi off). Close it instead of letting lwIP
                // retry for minutes while it holds a client slot and its unsent
                // data; the disconnect callback frees it. 10 s is well above the
                // WiFi stalls seen in the stream (up to ~3 s)
                client->setAckTimeout(10000);
                client->onTimeout([](void* cbArg, AsyncClient* c, uint32_t time) {
                    log_msg(LOG_INFO, "NMEA TCP client not acknowledging for %u ms, closing", (unsigned)time);
                    c->close();
                });
                if (g_tcpNmeaSender) {
                    client->setNoDelay(true);
                    // All clients run on the async_tcp task: one writer for the buffer
                    client->onData([](void* dataArg, AsyncClient* c, void* data, size_t len) {
                        if (udpRxBuffer && data && len) {
                            udpRxBuffer->write(static_cast<const uint8_t*>(data), len);
                            g_deviceStats.device4.rxPackets.fetch_add(1, std::memory_order_relaxed);
                        }
                    });
                    g_tcpNmeaSender->addClient(client);
                } else {
                    // Pipeline not created yet: refuse; the disconnect callback frees it
                    log_msg(LOG_WARNING, "NMEA TCP client refused: bridge not started yet");
                    client->close();
                }
            }, nullptr);
            g_nmeaTcpServer->begin();
            log_msg(LOG_INFO, "NMEA TCP server listening on port %u", config.device4_config.port);
        } else {
            log_msg(LOG_ERROR, "Failed to create NMEA TCP server");
        }
    }

    heapCheckpoint("network services");

    // Initialize web server
    webserver_init(&config, &systemState);
    heapCheckpoint("web server");
}

//================================================================
// BUTTON HANDLING
//================================================================

void bootButtonISR() {
    // Minimal ISR - just set flag and time
    systemState.buttonPressed = true;
    systemState.buttonPressTime = millis();
}

void handleButtonInput() {
  if (BOOT_BUTTON_PIN < 0) return;  // No button on this board

  static unsigned long buttonHoldStart = 0;
  static bool buttonHoldDetected = false;
  static bool clickProcessed = false;
  static int lastLedClickCount = 0;

  // Check for click timeout
  if (systemState.clickCount > 0 && millis() - systemState.lastClickTime >= CLICK_TIMEOUT) {
    log_msg(LOG_DEBUG, "Click timeout expired, resetting clickCount from %d to 0", systemState.clickCount);
    systemState.clickCount = 0;
  }

  // Update LED feedback when click count changes (only for modes where clicks do something)
  if ((bridgeMode == BRIDGE_STANDALONE || 
       (bridgeMode == BRIDGE_NET && config.wifi_mode == BRIDGE_WIFI_MODE_CLIENT)) &&
      systemState.clickCount != lastLedClickCount) {
    if (systemState.clickCount > 0) {
      led_blink_click_feedback(systemState.clickCount);
    }
    lastLedClickCount = systemState.clickCount;
  }

  bool buttonCurrentlyPressed = (digitalRead(BOOT_BUTTON_PIN) == LOW);

  // Handle button press event from ISR
  if (systemState.buttonPressed && !clickProcessed) {
    // Mark as processed but don't clear flag yet
    clickProcessed = true;
    buttonHoldStart = millis();  // Start tracking potential long press
  }

  // Handle long press
  if (buttonCurrentlyPressed && buttonHoldStart > 0) {
    if (!buttonHoldDetected && (millis() - buttonHoldStart > 5000)) {
      buttonHoldDetected = true;
      log_msg(LOG_INFO, "Button held for 5 seconds - resetting WiFi to defaults");

      config_reset_wifi(&config);
      config_save(&config);

      // Visual feedback
      led_rapid_blink(10, LED_WIFI_RESET_BLINK_MS);

      log_msg(LOG_INFO, "WiFi settings reset to defaults (AP mode), restarting...");
      vTaskDelay(pdMS_TO_TICKS(2000));  // Wait for LED blink to complete
      ESP.restart();
    }
  }

  // Handle button release (clicks)
  if (!buttonCurrentlyPressed && clickProcessed && !buttonHoldDetected) {
    // Button was released without long press - process as click
    systemState.buttonPressed = false;
    clickProcessed = false;

    unsigned long currentTime = systemState.buttonPressTime;

    log_msg(LOG_DEBUG, "Button click detected! Time: %lu, Last: %lu, Diff: %lu", 
            currentTime, systemState.lastClickTime, currentTime - systemState.lastClickTime);

    if (systemState.lastClickTime == 0 || (currentTime - systemState.lastClickTime < CLICK_TIMEOUT)) {
      systemState.clickCount = systemState.clickCount + 1;
      log_msg(LOG_DEBUG, "Click registered, count: %d", systemState.clickCount);

      // Check for triple click - enhanced logic
      if (systemState.clickCount >= WIFI_ACTIVATION_CLICKS && 
          (bridgeMode == BRIDGE_STANDALONE || 
           (bridgeMode == BRIDGE_NET && config.wifi_mode == BRIDGE_WIFI_MODE_CLIENT))) {
        
        preferences.begin("uartbridge", false);
        
        if (bridgeMode == BRIDGE_STANDALONE) {
          // From standalone → activate saved WiFi mode
          log_msg(LOG_INFO, "*** TRIPLE CLICK: Standalone -> Saved WiFi Mode ***");
          
          preferences.putBool("temp_net", true);
          if (config.wifi_mode == BRIDGE_WIFI_MODE_CLIENT) {
            preferences.putString("temp_net_mode", "CLIENT");  // Max 15 chars!
            log_msg(LOG_INFO, "*** Will start in WiFi Client mode ***");
          } else {
            preferences.putString("temp_net_mode", "AP");  // Max 15 chars!
            log_msg(LOG_INFO, "*** Will start in WiFi AP mode ***");
          }
        } else {
          // From active Client mode → force temporary AP mode
          log_msg(LOG_INFO, "*** TRIPLE CLICK: Client Mode -> Force AP Mode ***");
          preferences.putBool("temp_net", true);
          preferences.putString("temp_net_mode", "AP");  // Max 15 chars!
          log_msg(LOG_INFO, "*** Will force temporary AP mode ***");
        }
        
        preferences.end();
        
        log_msg(LOG_INFO, "*** Restarting in 1 second ***");
        vTaskDelay(pdMS_TO_TICKS(1000));
        ESP.restart();
      }
    } else {
      log_msg(LOG_DEBUG, "Click timeout exceeded (%lu ms), resetting to 1", currentTime - systemState.lastClickTime);
      systemState.clickCount = 1;
    }

    systemState.lastClickTime = currentTime;
  }

  // Reset states when button is released
  if (!buttonCurrentlyPressed) {
    if (buttonHoldDetected || clickProcessed) {
      systemState.buttonPressed = false;
      clickProcessed = false;
    }
    buttonHoldStart = 0;
    buttonHoldDetected = false;
  }
}

//================================================================
// TASK MANAGEMENT
//================================================================

void createMutexes() {
    // Create logging mutex
    logMutex = xSemaphoreCreateMutex();
    if (logMutex == NULL) {
        // Cannot use log_msg here as logging system not initialized
        return;
    }
}

void createTasks() {
    // Create UART bridge task on core 0 (multi-core ESP32)
    BaseType_t bridgeTaskCreated = xTaskCreatePinnedToCore(
        uartBridgeTask,        // Task function
        "UART_Bridge_Task",    // Task name
        BRIDGE_TASK_STACK,     // Stack size (measured peak ~2.7 KB in UART bridge + MAVLink mode)
        NULL,                  // Parameters
        UART_TASK_PRIORITY,    // Priority
        &uartBridgeTaskHandle, // Task handle
        UART_TASK_CORE         // Core 0 (dedicated for UART bridge)
    );

    if (bridgeTaskCreated == pdPASS) {
        log_msg(LOG_INFO, "UART Bridge task created on core %d (priority %d)", UART_TASK_CORE, UART_TASK_PRIORITY);
    } else {
        // No bridge task = nothing is forwarded, so don't look healthy: log the
        // failure and show the red fault blink. No restart — a persistent
        // low-heap condition would only turn into a reboot loop
        log_msg(LOG_ERROR, "Failed to create UART Bridge task (%u B stack) - bridge is NOT running",
                (unsigned)BRIDGE_TASK_STACK);
        led_set_mode(LED_MODE_SAFE_MODE);
    }

    // Check if we need sender task
    bool needSenderTask = false;

    // Check all possible sender configurations
    if (config.device2.role == D2_USB ||            // USB sender
        config.device2.role == D2_USB_SBUS_TEXT ||  // USB SBUS text output
        config.device2.role == D2_UART2 ||          // UART2 sender
        config.device2.role == D2_SBUS_IN ||        // SBUS input
        config.device2.role == D2_SBUS_OUT ||       // SBUS output
        config.device3.role == D3_UART3_MIRROR ||   // UART3 mirror
        config.device3.role == D3_UART3_BRIDGE ||   // UART3 bridge
        config.device3.role == D3_SBUS_IN ||        // SBUS input
        config.device3.role == D3_SBUS_OUT ||       // SBUS output
        config.device4.role == D4_NETWORK_BRIDGE || // UDP bridge
        config.device4.role == D4_LOG_NETWORK ||    // UDP logger
        config.device4.role == D4_NMEA_TCP) {       // NMEA TCP server (queued sentences)
        needSenderTask = true;
    }

#if defined(MINIKIT_BT_ENABLED) || defined(BLE_ENABLED)
    // Device 5 Bluetooth (SPP or BLE)
    if (config.device5_config.role != D5_NONE) {
        needSenderTask = true;
    }
#endif

    // Create sender task only if needed
    if (needSenderTask) {
        TaskHandle_t senderTaskHandle;
        BaseType_t senderTaskCreated = xTaskCreatePinnedToCore(
            senderTask,                      // Function
            "sender_task",                   // Name
            4096,                            // Stack size
            NULL,                            // Parameter
            UART_TASK_PRIORITY - 2,          // Priority (lower than main UART task)
            &senderTaskHandle,               // Handle
            UART_TASK_CORE                   // Same core as UART task
        );

        if (senderTaskCreated == pdPASS) {
            log_msg(LOG_INFO, "Sender task created on core %d (priority %d)",
                    UART_TASK_CORE, UART_TASK_PRIORITY - 2);
        } else {
            log_msg(LOG_ERROR, "Failed to create sender task (4096 B stack) - queued senders will not drain");
            led_set_mode(LED_MODE_SAFE_MODE);
        }
    } else {
        log_msg(LOG_INFO, "No senders configured, sender task not created");
    }
}

//================================================================
// WiFi Manager Callbacks
//================================================================

void on_wifi_connected() {
    log_msg(LOG_INFO, "WiFi Manager: Client connected successfully");

    // Set LED mode for connected client (coordinates with BLE state)
    led_set_wifi_mode(LED_MODE_WIFI_CLIENT_CONNECTED);

    // Set network event group bit for Device 4 synchronization
    if (networkEventGroup) {
        xEventGroupSetBits(networkEventGroup, NETWORK_CONNECTED_BIT);
    }
}

void on_wifi_disconnected() {
    log_msg(LOG_WARNING, "WiFi Manager: Client disconnected");

    // Clear network event group bit
    if (networkEventGroup) {
        xEventGroupClearBits(networkEventGroup, NETWORK_CONNECTED_BIT);
    }
}