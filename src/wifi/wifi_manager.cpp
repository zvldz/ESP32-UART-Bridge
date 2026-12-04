// Project headers
#include "wifi_manager.h"
#include "config.h"
#include "logging.h"
#include "defines.h"
#include "leds.h"
#include "diagnostics.h"
#include "scheduler_tasks.h"
#include "../web/web_interface.h"
#include "wifi_network_select.h"

// ESP-IDF headers
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "mdns.h"

// System/Arduino headers
#include <string.h>
#include <DNSServer.h>
#include "../protocols/tcp_nmea_sender.h"

// External objects
extern Config config;
extern SystemState systemState;

// === Static variables (module state) ===

// ESP-IDF global variables
static esp_netif_t* sta_netif = NULL;
static esp_netif_t* ap_netif = NULL;
static bool wifi_initialized = false;
static volatile bool wifiStopping = false;  // Flag to prevent event handler work during stop

// Client connection state
static unsigned long lastScanTime = 0;
static unsigned long lastConnectAttempt = 0;
static bool scanInProgress = false;
static bool connectInProgress = false;
static bool targetNetworkFound = false;
static int scanFailureCount = 0;

// Multi-network support
static int currentNetworkIndex = -1;                      // Which network we're trying (-1 = none)
static bool networkAuthFailed[MAX_WIFI_NETWORKS] = {};    // Auth failed flags (session only)
static int perNetworkRetryCount[MAX_WIFI_NETWORKS] = {};  // Consecutive failed attempts per network
static bool networkProven[MAX_WIFI_NETWORKS] = {};        // Connected at least once (session only)

// Internal state for client mode
static String targetSSID;
static String targetPassword;
// mDNS is started and freed only on the loop task (wifiProcess); the WiFi
// event handler (sys_evt) just requests it
static volatile bool mdnsInitNeeded = false;
static volatile bool mdnsFreeNeeded = false;
static String clientIP;

// Deferred WiFi reconnect (avoid blocking event handler)
static esp_timer_handle_t reconnect_timer = NULL;

static void wifi_reconnect_timer_cb(void* arg) {
    connectInProgress = true;
    lastConnectAttempt = millis();
    esp_wifi_connect();
    log_msg(LOG_INFO, "Deferred retry to %s", targetSSID.c_str());
}

// Helper: Reset auth failed flags (called on config change)
void wifiResetAuthFlags() {
    for (int i = 0; i < MAX_WIFI_NETWORKS; i++) {
        networkAuthFailed[i] = false;
        perNetworkRetryCount[i] = 0;
        networkProven[i] = false;
    }
    currentNetworkIndex = -1;
}

// Helper: Check if all configured networks have auth failures
static bool allNetworksAuthFailed() {
    for (int i = 0; i < MAX_WIFI_NETWORKS; i++) {
        if (!config.wifi_networks[i].ssid.isEmpty() && !networkAuthFailed[i]) {
            return false;  // At least one network hasn't failed yet
        }
    }
    return true;  // All configured networks have failed
}

// Helper: Find next network to try after auth failure
static int findNextNetworkToTry(int afterIndex) {
    for (int i = afterIndex + 1; i < MAX_WIFI_NETWORKS; i++) {
        if (!config.wifi_networks[i].ssid.isEmpty() && !networkAuthFailed[i]) {
            return i;
        }
    }
    return -1;  // No more networks to try
}

// Event group for network status
EventGroupHandle_t networkEventGroup = NULL;

// Error counters for bootloop protection
RTC_DATA_ATTR int wifiInitFailCount = 0;

// DNS server for captive portal
DNSServer* dnsServer = nullptr;

// === Forward declarations ===

// Helper functions for consistent error handling
static esp_err_t handleEspError(esp_err_t ret, const char* operation, bool incrementFailCount = false) {
    if (ret != ESP_OK) {
        log_msg(LOG_ERROR, "Failed to %s: %s", operation, esp_err_to_name(ret));
        if (incrementFailCount) wifiInitFailCount++;
        return ret;
    }
    return ESP_OK;
}

static void logMdnsError(esp_err_t ret, const char* operation) {
    if (ret != ESP_OK) {
        log_msg(LOG_WARNING, "mDNS %s failed: %s", operation, esp_err_to_name(ret));
    }
}

static void setWifiCredentials(wifi_config_t* config, bool isAP, const String& ssid, const String& password) {
    char* ssidPtr = isAP ? reinterpret_cast<char*>(config->ap.ssid) : reinterpret_cast<char*>(config->sta.ssid);
    char* passPtr = isAP ? reinterpret_cast<char*>(config->ap.password) : reinterpret_cast<char*>(config->sta.password);
    strncpy(ssidPtr, ssid.c_str(), WIFI_SSID_MAX_LEN);
    strncpy(passPtr, password.c_str(), WIFI_PASSWORD_MAX_LEN);
    if (isAP) {
        // A 32-character SSID fills the field without a terminator: give the
        // length explicitly instead of letting the driver strlen() it
        config->ap.ssid_len = (uint8_t)min((size_t)ssid.length(), (size_t)WIFI_SSID_MAX_LEN);
    }
}

// Generate unique device hostname (lowercase, DNS-compatible)
// Used for both mDNS and AP SSID. Saves to config on first generation.
// Format: esp-bridge-XXXX (short and memorable)
String generateDeviceHostname() {
    // Use configured hostname if already set
    if (!config.mdns_hostname.isEmpty()) {
        return config.mdns_hostname;
    }

    // Generate short hostname: ESP-Bridge-XXXX (mixed case, matches AP SSID)
    uint8_t mac[6];
    esp_wifi_get_mac(WIFI_IF_STA, mac);
    char hostname[20];
    sprintf(hostname, "ESP-Bridge-%02x%02x", mac[4], mac[5]);

    // Save generated hostname to config
    config.mdns_hostname = hostname;
    config_save(&config);
    log_msg(LOG_INFO, "Device hostname generated and saved: %s", hostname);

    return String(hostname);
}

// Apply unique suffix to AP SSID (called once on first AP start when SSID is empty)
// Format: ESP-Bridge-XXXX (mixed case, matching hostname pattern)
static void applyUniqueSSIDSuffix() {
    // Only generate unique SSID if empty - respect any user-configured value including "ESP-Bridge"
    if (!config.ssid.isEmpty()) {
        return;
    }

    // Generate SSID from MAC (same suffix as hostname)
    uint8_t mac[6];
    esp_wifi_get_mac(WIFI_IF_STA, mac);
    char uniqueSSID[20];
    sprintf(uniqueSSID, "ESP-Bridge-%02x%02x", mac[4], mac[5]);

    // Update config and save
    config.ssid = uniqueSSID;
    config_save(&config);

    log_msg(LOG_INFO, "AP SSID set to unique name: %s", uniqueSSID);
}

// Track if mDNS is already initialized
static bool mdnsInitialized = false;

// Initialize mDNS service with hostname and HTTP service registration
// Can be called directly (AP mode) or via flag (Client mode from event handler)
static void initMdnsService(bool force = false) {
    // Skip if called via flag but flag not set
    if (!force && !mdnsInitNeeded) return;

    // Skip if already initialized
    if (mdnsInitialized) {
        mdnsInitNeeded = false;
        return;
    }

    esp_err_t mdns_ret = mdns_init();
    if (mdns_ret == ESP_OK) {
        String hostname = generateDeviceHostname();

        // Follow ESP-IDF documentation pattern exactly
        esp_err_t hostname_ret = mdns_hostname_set(hostname.c_str());
        esp_err_t instance_ret = mdns_instance_name_set(config.device_name.c_str());
        esp_err_t service_ret = mdns_service_add(NULL, "_http", "_tcp", WIFI_MDNS_SERVICE_PORT, NULL, 0);

        log_msg(LOG_INFO, "mDNS initialized: %s.local (%s)", hostname.c_str(), config.device_name.c_str());

        logMdnsError(hostname_ret, "hostname set");
        logMdnsError(instance_ret, "instance set");
        logMdnsError(service_ret, "service add");

        mdnsInitialized = true;
    } else {
        logMdnsError(mdns_ret, "initialization");
    }

    mdnsInitNeeded = false;  // Reset flag
}

// === Public functions ===

// Static event handler
static void wifi_event_handler(void* arg, esp_event_base_t event_base,
                               int32_t event_id, void* event_data) {
    if (event_base == WIFI_EVENT) {
        switch (event_id) {
            case WIFI_EVENT_STA_START:
                log_msg(LOG_DEBUG, "WiFi STA started");
                esp_wifi_connect();
                break;

            case WIFI_EVENT_STA_CONNECTED:
                {
                    wifi_event_sta_connected_t* event = static_cast<wifi_event_sta_connected_t*>(event_data);
                    log_msg(LOG_INFO, "WiFi connected to %s", reinterpret_cast<char*>(event->ssid));
                }
                break;

            case WIFI_EVENT_STA_DISCONNECTED:
                {
                    // Skip processing if WiFi is stopping (prevents stack overflow)
                    if (wifiStopping) break;

                    wifi_event_sta_disconnected_t* event = static_cast<wifi_event_sta_disconnected_t*>(event_data);
                    log_msg(LOG_WARNING, "WiFi disconnected: Disconnect reason: %d", event->reason);

                    // Check if this is an authentication failure
                    bool isAuthError = (event->reason == WIFI_REASON_AUTH_FAIL ||
                                        event->reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
                                        event->reason == WIFI_REASON_AUTH_EXPIRE);

                    // Handle based on current state and history
                    if (systemState.wifiClientState == CLIENT_CONNECTED) {
                        // We were connected - immediately scan for any available network
                        log_msg(LOG_INFO, "Was connected, will scan for available networks");
                        systemState.wifiClientState = CLIENT_SCANNING;
                        systemState.wifiRetryCount = 0;
                        lastScanTime = 0;
                        targetNetworkFound = false;
                        scanInProgress = false;
                        connectInProgress = false;
                    }
                    else if (connectInProgress && systemState.wifiClientState != CLIENT_WRONG_PASSWORD) {
                        connectInProgress = false;

                        // Track retries per network
                        if (currentNetworkIndex >= 0 && currentNetworkIndex < MAX_WIFI_NETWORKS) {
                            perNetworkRetryCount[currentNetworkIndex]++;
                            log_msg(LOG_DEBUG, "Network #%d '%s' connection attempt #%d failed",
                                    currentNetworkIndex + 1, targetSSID.c_str(),
                                    perNetworkRetryCount[currentNetworkIndex]);

                            // Check if this network has reached max retries for auth errors.
                            // A network that has connected in this session has proven its
                            // credentials: auth-class reasons there (handshake timeouts on a
                            // weak link) never mark it - it keeps being retried in rotation
                            if (isAuthError && !networkProven[currentNetworkIndex] &&
                                perNetworkRetryCount[currentNetworkIndex] >= WIFI_CLIENT_MAX_RETRIES) {
                                // Mark this network as auth failed
                                networkAuthFailed[currentNetworkIndex] = true;
                                log_msg(LOG_WARNING, "Network #%d '%s' marked as auth failed",
                                        currentNetworkIndex + 1, targetSSID.c_str());

                                // Check if ALL networks have failed
                                if (allNetworksAuthFailed()) {
                                    log_msg(LOG_WARNING, "All configured networks have auth failures - stopping");
                                    systemState.wifiClientState = CLIENT_WRONG_PASSWORD;
                                    led_set_wifi_mode(LED_MODE_WIFI_CLIENT_ERROR);
                                    tLedMonitor.enable();
                                    targetNetworkFound = false;
                                }
                                else {
                                    // Try next network via scan
                                    log_msg(LOG_INFO, "Will try other configured networks");
                                    systemState.wifiClientState = CLIENT_SCANNING;
                                    tLedMonitor.enable();
                                    lastScanTime = 0;
                                    scanInProgress = false;
                                }
                            }
                            else if (targetNetworkFound && perNetworkRetryCount[currentNetworkIndex] < WIFI_CLIENT_MAX_RETRIES) {
                                // Network is still available, retry via deferred timer
                                // (never block event handler with vTaskDelay — causes mutex assert)
                                log_msg(LOG_DEBUG, "Scheduling retry in %dms...", WIFI_RECONNECT_DELAY_MS);
                                systemState.wifiClientState = CLIENT_CONNECTING;

                                if (reconnect_timer) {
                                    esp_timer_start_once(reconnect_timer,
                                        WIFI_RECONNECT_DELAY_MS * 1000);  // us
                                }
                            }
                            else {
                                // Network not found or other error - scan for alternatives
                                systemState.wifiClientState = CLIENT_SCANNING;
                                tLedMonitor.enable();
                                lastScanTime = 0;
                                scanInProgress = false;
                            }
                        }
                        else {
                            // No current network index - just scan
                            systemState.wifiClientState = CLIENT_SCANNING;
                            tLedMonitor.enable();
                            lastScanTime = 0;
                            scanInProgress = false;
                        }
                    }

                    systemState.wifiClientConnected = false;
                    xEventGroupClearBits(networkEventGroup, NETWORK_CONNECTED_BIT);

                    // Clean up mDNS when disconnected - deferred to wifiProcess(),
                    // which may be running initMdnsService() right now
                    mdnsInitNeeded = false;
                    mdnsFreeNeeded = true;
                }
                break;

            case WIFI_EVENT_SCAN_DONE:
                {
                    scanInProgress = false;
                    uint16_t networksFound = 0;
                    esp_wifi_scan_get_ap_num(&networksFound);
                    log_msg(LOG_DEBUG, "WiFi scan complete, found %d networks", networksFound);

                    // Mark which configured networks are in the scan results. A hidden
                    // network never appears there by name: it counts as visible and is
                    // tried directly (esp_wifi_connect probes for its SSID)
                    bool configured[MAX_WIFI_NETWORKS] = {};
                    bool visible[MAX_WIFI_NETWORKS] = {};
                    for (int cfgIdx = 0; cfgIdx < MAX_WIFI_NETWORKS; cfgIdx++) {
                        if (config.wifi_networks[cfgIdx].ssid.isEmpty()) continue;
                        configured[cfgIdx] = true;
                        visible[cfgIdx] = config.wifi_networks[cfgIdx].hidden;
                    }
                    if (networksFound > 0) {
                        wifi_ap_record_t* ap_records = static_cast<wifi_ap_record_t*>(malloc(networksFound * sizeof(wifi_ap_record_t)));
                        if (ap_records) {
                            esp_wifi_scan_get_ap_records(&networksFound, ap_records);

                            for (int cfgIdx = 0; cfgIdx < MAX_WIFI_NETWORKS; cfgIdx++) {
                                if (!configured[cfgIdx] || visible[cfgIdx]) continue;
                                for (int scanIdx = 0; scanIdx < networksFound; scanIdx++) {
                                    if (strcmp(reinterpret_cast<char*>(ap_records[scanIdx].ssid),
                                               config.wifi_networks[cfgIdx].ssid.c_str()) == 0) {
                                        visible[cfgIdx] = true;
                                        break;
                                    }
                                }
                            }

                            free(ap_records);
                        }
                    }

                    // Priority order, rotating past networks that used up their attempts
                    int foundNetworkIndex = wifiSelectNetwork(configured, visible, networkAuthFailed,
                                                              perNetworkRetryCount, MAX_WIFI_NETWORKS,
                                                              WIFI_CLIENT_MAX_RETRIES);

                    if (foundNetworkIndex >= 0 && !connectInProgress &&
                        systemState.wifiClientState != CLIENT_WRONG_PASSWORD) {
                        // Network found, configure and connect
                        currentNetworkIndex = foundNetworkIndex;
                        targetSSID = config.wifi_networks[foundNetworkIndex].ssid;
                        targetPassword = config.wifi_networks[foundNetworkIndex].password;
                        targetNetworkFound = true;

                        // Update WiFi config with new credentials
                        wifi_config_t wifi_config = {};
                        setWifiCredentials(&wifi_config, false, targetSSID, targetPassword);
                        esp_wifi_set_config(WIFI_IF_STA, &wifi_config);

                        systemState.wifiClientState = CLIENT_CONNECTING;
                        connectInProgress = true;
                        lastConnectAttempt = millis();

                        log_msg(LOG_INFO, "Network #%d '%s' found, attempting connection",
                                foundNetworkIndex + 1, targetSSID.c_str());

                        esp_wifi_connect();
                    }
                    else if (foundNetworkIndex < 0) {
                        // No configured network found in scan
                        // But only change state if not already connected (race condition protection)
                        if (systemState.wifiClientState != CLIENT_CONNECTED) {
                            targetNetworkFound = false;
                            systemState.wifiClientState = CLIENT_NO_SSID;
                            led_set_wifi_mode(LED_MODE_WIFI_CLIENT_SEARCHING);

                            // Enable LED task for searching animation
                            tLedMonitor.enable();
                            log_msg(LOG_DEBUG, "No configured networks found in scan");
                        }
                    }
                }
                break;

            case WIFI_EVENT_AP_STACONNECTED:
                {
                    // Skip processing if WiFi is stopping
                    if (wifiStopping) break;

                    wifi_event_ap_staconnected_t* event = static_cast<wifi_event_ap_staconnected_t*>(event_data);
                    log_msg(LOG_INFO, "AP client connected, MAC: %02x:%02x:%02x:%02x:%02x:%02x",
                            event->mac[0], event->mac[1], event->mac[2],
                            event->mac[3], event->mac[4], event->mac[5]);

                    // Cancel auto-disable timer when client connects (TEMPORARY mode)
                    extern void cancelWiFiTimeout();
                    cancelWiFiTimeout();
                }
                break;

            case WIFI_EVENT_AP_STADISCONNECTED:
                {
                    // Skip processing if WiFi is stopping (prevents stack overflow)
                    if (wifiStopping) break;

                    wifi_event_ap_stadisconnected_t* event = static_cast<wifi_event_ap_stadisconnected_t*>(event_data);
                    log_msg(LOG_INFO, "AP client disconnected, MAC: %02x:%02x:%02x:%02x:%02x:%02x",
                            event->mac[0], event->mac[1], event->mac[2],
                            event->mac[3], event->mac[4], event->mac[5]);

                    // Restart auto-disable timer if no clients left (any temporary
                    // network: connecting a client cancelled it unconditionally)
                    if (systemState.isTemporaryNetwork) {
                        wifi_sta_list_t sta_list;
                        esp_wifi_ap_get_sta_list(&sta_list);
                        if (sta_list.num == 0) {
                            extern void startWiFiTimeout();
                            startWiFiTimeout();
                            log_msg(LOG_INFO, "No clients left, restarting auto-disable timer");
                        }
                    }
                }
                break;
        }
    } else if (event_base == IP_EVENT) {
        switch (event_id) {
            case IP_EVENT_STA_GOT_IP:
                {
                    ip_event_got_ip_t* event = static_cast<ip_event_got_ip_t*>(event_data);
                    char ipAddressStr[16];
                    sprintf(ipAddressStr, IPSTR, IP2STR(&event->ip_info.ip));
                    log_msg(LOG_INFO, "WiFi got IP: %s", ipAddressStr);

                    systemState.wifiClientState = CLIENT_CONNECTED;
                    systemState.wifiClientConnected = true;
                    systemState.wifiRetryCount = 0;
                    scanFailureCount = 0;
                    targetNetworkFound = true;

                    // A successful connection ends the rotation round: only
                    // consecutive failures count, and the next outage starts
                    // again from the highest-priority network
                    for (int i = 0; i < MAX_WIFI_NETWORKS; i++) {
                        perNetworkRetryCount[i] = 0;
                    }
                    if (currentNetworkIndex >= 0 && currentNetworkIndex < MAX_WIFI_NETWORKS) {
                        networkProven[currentNetworkIndex] = true;
                    }
                    connectInProgress = false;

                    // Set flag and IP to initialize mDNS outside of event handler
                    mdnsInitNeeded = true;
                    clientIP = String(ipAddressStr);
                    systemState.wifiClientConnected = true;

                    // Set network connected bit
                    xEventGroupSetBits(networkEventGroup, NETWORK_CONNECTED_BIT);
                    led_set_wifi_mode(LED_MODE_WIFI_CLIENT_CONNECTED);

                    // Restart auto-disable timer - give 5 min for browser access
                    extern void resetWiFiTimeout();
                    resetWiFiTimeout();

                    // Disable LED task - stable connection, no animation needed
                    tLedMonitor.disable();
                }
                break;
        }
    }
}

esp_err_t wifiInit() {
    // Check safe mode (Device 4)
    if (config.device4.role != D4_NONE && wifiInitFailCount >= 3) {
        log_msg(LOG_WARNING, "WiFi in safe mode after 3 failures");
        systemState.wifiSafeMode = true;
        return ESP_FAIL;
    }

    if (wifi_initialized) {
        return ESP_OK;
    }

    // Initialize NVS
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    // Check memory
    if (ESP.getFreeHeap() < WIFI_MIN_HEAP_BYTES) {
        log_msg(LOG_ERROR, "Not enough heap for WiFi: %d", ESP.getFreeHeap());
        wifiInitFailCount++;
        return ESP_ERR_NO_MEM;
    }

    // Initialize TCP/IP
    ret = esp_netif_init();
    if (handleEspError(ret, "init netif", true) != ESP_OK) return ret;

    // Event loop
    ret = esp_event_loop_create_default();
    if (ret != ESP_ERR_INVALID_STATE && handleEspError(ret, "create event loop", true) != ESP_OK) return ret;

    // Create network interfaces
    sta_netif = esp_netif_create_default_wifi_sta();
    ap_netif = esp_netif_create_default_wifi_ap();

    if (!sta_netif || !ap_netif) {
        log_msg(LOG_ERROR, "Failed to create netif interfaces");
        wifiInitFailCount++;
        return ESP_ERR_NO_MEM;
    }

    // WiFi configuration
    wifi_init_config_t wifiConfig = WIFI_INIT_CONFIG_DEFAULT();
    ret = esp_wifi_init(&wifiConfig);

    if (handleEspError(ret, "init WiFi", true) != ESP_OK) return ret;

    // Create deferred reconnect timer (non-blocking retry from event handler)
    const esp_timer_create_args_t timer_args = {
        .callback = wifi_reconnect_timer_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "wifi_reconnect",
        .skip_unhandled_events = true,
    };
    esp_timer_create(&timer_args, &reconnect_timer);

    // Register event handlers
    ret = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL);
    if (handleEspError(ret, "register WiFi event handler", true) != ESP_OK) return ret;

    ret = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL);
    if (handleEspError(ret, "register IP event handler", true) != ESP_OK) return ret;

    // Create event group for network synchronization
    networkEventGroup = xEventGroupCreate();
    if (!networkEventGroup) {
        log_msg(LOG_ERROR, "Failed to create network event group");
        wifiInitFailCount++;
        return ESP_ERR_NO_MEM;
    }

    // Initialize client state
    systemState.wifiClientState = CLIENT_IDLE;
    systemState.wifiClientConnected = false;
    systemState.wifiRetryCount = 0;

    wifi_initialized = true;
    wifiInitFailCount = 0;  // Success - reset counter

    log_msg(LOG_INFO, "WiFi Manager initialized successfully");
    return ESP_OK;
}

esp_err_t wifiStartClient() {
    if (!wifi_initialized) {
        log_msg(LOG_ERROR, "WiFi not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    // Count configured networks
    int networkCount = 0;
    for (int i = 0; i < MAX_WIFI_NETWORKS; i++) {
        if (!config.wifi_networks[i].ssid.isEmpty()) {
            networkCount++;
            log_msg(LOG_DEBUG, "Configured network #%d: %s", i + 1, config.wifi_networks[i].ssid.c_str());
        }
    }

    if (networkCount == 0) {
        log_msg(LOG_WARNING, "No WiFi networks configured for Client mode");
        return ESP_ERR_INVALID_ARG;
    }

    log_msg(LOG_INFO, "Starting WiFi Client mode with %d configured networks", networkCount);

    // Reset multi-network state
    wifiResetAuthFlags();

    // Use first network for initial config (will be updated on scan)
    targetSSID = config.wifi_networks[0].ssid;
    targetPassword = config.wifi_networks[0].password;

    // Convert String to char*
    wifi_config_t wifi_config = {};
    setWifiCredentials(&wifi_config, false, targetSSID, targetPassword);

    // CRITICAL: Set STA mode only
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));

    // CRITICAL: Set DHCP hostname BEFORE starting WiFi
    String hostname = generateDeviceHostname();
    esp_err_t hostname_ret = esp_netif_set_hostname(sta_netif, hostname.c_str());
    log_msg(LOG_INFO, "DHCP hostname set to: %s (%s)", hostname.c_str(), esp_err_to_name(hostname_ret));

    ESP_ERROR_CHECK(esp_wifi_start());

    // Set power parameters
    esp_wifi_set_max_tx_power(config.wifi_tx_power);

    // Start with a scan to find available networks
    systemState.wifiClientState = CLIENT_SCANNING;
    led_set_wifi_mode(LED_MODE_WIFI_CLIENT_SEARCHING);

    // Enable LED task for searching animation
    tLedMonitor.enable();

    esp_err_t scan_ret = esp_wifi_scan_start(NULL, false);
    if (scan_ret == ESP_OK) {
        scanInProgress = true;
        lastScanTime = millis();
        log_msg(LOG_DEBUG, "Initial WiFi scan started");
    } else {
        log_msg(LOG_WARNING, "Failed to start initial scan: %s", esp_err_to_name(scan_ret));
    }

    return ESP_OK;
}

esp_err_t wifiStartAP(const String& ssid, const String& password) {
    if (!wifi_initialized) {
        log_msg(LOG_ERROR, "WiFi not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    // Apply unique suffix to default SSID if needed
    applyUniqueSSIDSuffix();

    // Use config.ssid which may have been updated with unique suffix
    log_msg(LOG_INFO, "Starting WiFi AP mode: %s", config.ssid.c_str());

    wifi_config_t wifi_config = {};
    setWifiCredentials(&wifi_config, true, config.ssid, password);
    wifi_config.ap.authmode = WIFI_AUTH_WPA_WPA2_PSK;
    wifi_config.ap.max_connection = 4;

    // Use configured channel (1-13), default to 1 if invalid
    uint8_t channel = config.wifi_ap_channel;
    if (channel < 1 || channel > 13) channel = 1;
    wifi_config.ap.channel = channel;
    log_msg(LOG_INFO, "AP channel: %d", channel);

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    // Set power parameters
    esp_wifi_set_max_tx_power(config.wifi_tx_power);

    // Initialize DNS server for captive portal using Arduino DNSServer
    if (!dnsServer) {
        dnsServer = new DNSServer();
        dnsServer->start(53, "*", IPAddress(192, 168, 4, 1));
        log_msg(LOG_INFO, "DNS Server started for captive portal (Arduino DNSServer)");
    }

    // Initialize mDNS for AP mode (allows hostname.local access)
    initMdnsService(true);

    led_set_wifi_mode(LED_MODE_WIFI_ON);

    // Disable LED task - AP mode is stable
    tLedMonitor.disable();

    return ESP_OK;
}

void wifiStop() {
    if (!wifi_initialized) {
        log_msg(LOG_WARNING, "wifiStop: WiFi not initialized");
        return;
    }

    uint32_t heapBefore = ESP.getFreeHeap();
    log_msg(LOG_INFO, "Stopping WiFi and releasing memory (heap: %u)", heapBefore);

    // Set flag BEFORE stopping to prevent event handlers from doing work
    wifiStopping = true;

    // 1. Disable network tasks (prevents race conditions with senders/listeners)
    disableNetworkTasks();

    // 2. Stop the web server (object kept alive for its open connections)
    webserver_stop();

    // 3. Close UDP transport (stop listener, UdpSender has wifiIsReady() guard)
    extern AsyncUDP* udpTransport;
    if (udpTransport) {
        udpTransport->close();
    }

    // 3b. NMEA TCP server: drop and close the clients through the sender (it
    // keeps running and stops writing once its list is empty), then stop
    // listening. The server object is kept, like the web server above
    extern AsyncServer* g_nmeaTcpServer;
    extern TcpNmeaSender* g_tcpNmeaSender;
    if (g_tcpNmeaSender) {
        g_tcpNmeaSender->closeAll();
    }
    if (g_nmeaTcpServer) {
        g_nmeaTcpServer->end();
    }

    // 4. Clean up DNS server
    if (dnsServer) {
        dnsServer->stop();
        delete dnsServer;
        dnsServer = nullptr;
    }

    // 5. Clean up mDNS (and drop pending requests: they belong to this session)
    mdns_free();
    mdnsInitialized = false;
    mdnsFreeNeeded = false;
    mdnsInitNeeded = false;

    // 6. Stop WiFi radio
    esp_err_t ret = esp_wifi_stop();
    if (ret != ESP_OK) {
        log_msg(LOG_ERROR, "esp_wifi_stop failed: %s", esp_err_to_name(ret));
    }

    // 7. Stop reconnect timer (prevent pending callbacks)
    if (reconnect_timer) {
        esp_timer_stop(reconnect_timer);
        esp_timer_delete(reconnect_timer);
        reconnect_timer = NULL;
    }

    // 8. Unregister event handlers before deinit
    esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler);
    esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler);

    // 9. Full WiFi deinit — release WiFi stack memory (~40-50 KB)
    ret = esp_wifi_deinit();
    if (ret != ESP_OK) {
        log_msg(LOG_ERROR, "esp_wifi_deinit failed: %s", esp_err_to_name(ret));
    }

    // 10. Destroy network interfaces
    if (ap_netif) {
        esp_netif_destroy(ap_netif);
        ap_netif = NULL;
    }
    if (sta_netif) {
        esp_netif_destroy(sta_netif);
        sta_netif = NULL;
    }

    // Mark WiFi as fully deinitialized (cannot restart without reboot)
    wifi_initialized = false;
    wifiStopping = false;

    // Update LED to show WiFi is off
    led_set_wifi_mode(LED_MODE_OFF);

    // Switch to standalone mode
    extern BridgeMode bridgeMode;
    bridgeMode = BRIDGE_STANDALONE;

    // Enable standalone tasks (includes LED monitoring)
    enableStandaloneTasks();

    uint32_t heapAfter = ESP.getFreeHeap();
    log_msg(LOG_INFO, "WiFi stopped, freed %u bytes (heap: %u)", heapAfter - heapBefore, heapAfter);
}

void wifiProcess() {
    // Skip if WiFi is not running
    if (!wifi_initialized || wifiStopping) return;

    // Free / initialize mDNS if requested (safely outside event handler;
    // free first so a quick disconnect + reconnect restarts it cleanly)
    if (mdnsFreeNeeded) {
        mdnsFreeNeeded = false;
        mdns_free();
        mdnsInitialized = false;
        log_msg(LOG_DEBUG, "mDNS freed on disconnect");
    }
    initMdnsService();

    // Only process in client mode, skip when connected or inactive
    if (systemState.wifiClientState == CLIENT_IDLE ||
        systemState.wifiClientState == CLIENT_WRONG_PASSWORD ||
        systemState.wifiClientState == CLIENT_CONNECTED) return;

    unsigned long now = millis();

    // Handle connection timeout
    if (connectInProgress && (now - lastConnectAttempt > WIFI_CONNECT_TIMEOUT_MS)) {
        log_msg(LOG_WARNING, "Connection attempt timed out");
        esp_wifi_disconnect();
        // Let the disconnect event handler manage the retry logic
    }

    // Handle periodic scanning
    if (!scanInProgress && !connectInProgress &&
        systemState.wifiClientState != CLIENT_CONNECTED &&
        (now - lastScanTime > WIFI_CLIENT_SCAN_INTERVAL_MS)) {
        log_msg(LOG_DEBUG, "Starting periodic WiFi scan");

        esp_err_t scan_ret = esp_wifi_scan_start(NULL, false);
        if (scan_ret == ESP_OK) {
            scanInProgress = true;
            lastScanTime = now;
            scanFailureCount = 0;
        } else {
            // Scan failed to start
            scanFailureCount++;
            log_msg(LOG_WARNING, "WiFi scan failed to start (attempt %d): %s", scanFailureCount, esp_err_to_name(scan_ret));

            if (scanFailureCount >= 10) {
                // Too many failures - try to recover
                log_msg(LOG_WARNING, "Too many scan failures, attempting WiFi reset");
                // If still failing after reset, reboot might be needed
                if (scanFailureCount >= 20) {
                    log_msg(LOG_ERROR, "WiFi subsystem unrecoverable, rebooting...");
                    ESP.restart();
                }

                esp_wifi_stop();
                vTaskDelay(pdMS_TO_TICKS(1000));
                esp_wifi_start();
                scanFailureCount = 0;
            }

            // Retry scan after 1 second
            lastScanTime = now - (WIFI_CLIENT_SCAN_INTERVAL_MS - 1000);
        }
    }

    // Process DNS server if active
    if (dnsServer) {
        dnsServer->processNextRequest();
    }
}

bool wifiIsReady() {
    // Not ready if WiFi not initialized or stopping
    if (!wifi_initialized || wifiStopping) return false;

    if (config.wifi_mode == BRIDGE_WIFI_MODE_CLIENT) {
        // Client mode - check if connected to AP
        return systemState.wifiClientConnected;
    } else {
        // AP mode - check if any clients connected
        wifi_sta_list_t sta_list;
        if (esp_wifi_ap_get_sta_list(&sta_list) == ESP_OK) {
            return sta_list.num > 0;
        }
        return false;
    }
}

String wifiGetIP() {
    if (!wifi_initialized) return "0.0.0.0";

    esp_netif_ip_info_t ip_info;
    if (esp_netif_get_ip_info(sta_netif, &ip_info) == ESP_OK) {
        char ip_str[16];
        sprintf(ip_str, IPSTR, IP2STR(&ip_info.ip));
        return String(ip_str);
    }
    return "0.0.0.0";
}

String wifiGetBroadcastIP() {
    if (!wifi_initialized) return "0.0.0.0";

    esp_netif_ip_info_t ip_info;
    if (esp_netif_get_ip_info(sta_netif, &ip_info) == ESP_OK && ip_info.ip.addr != 0) {
        // Subnet broadcast: host bits of the local address set to 1
        // (not always x.x.x.255 - e.g. iPhone hotspot is /28)
        uint32_t bcast = ip_info.ip.addr | ~ip_info.netmask.addr;
        char ip_str[16];
        uint8_t* ip = (uint8_t*)&bcast;
        sprintf(ip_str, "%d.%d.%d.%d", ip[0], ip[1], ip[2], ip[3]);
        return String(ip_str);
    }
    return "0.0.0.0";
}

int wifiGetRSSI() {
    if (!wifi_initialized) return 0;

    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        return ap.rssi;
    }
    return 0;
}

int rssiToPercent(int rssi) {
    if (rssi >= WIFI_RSSI_EXCELLENT) return 100;
    if (rssi <= WIFI_RSSI_POOR) return 0;
    return (rssi - WIFI_RSSI_POOR) * 100 / (WIFI_RSSI_EXCELLENT - WIFI_RSSI_POOR);
}

String wifiGetConnectedSSID() {
    if (!wifi_initialized || !systemState.wifiClientConnected) {
        return "";
    }
    return targetSSID;
}