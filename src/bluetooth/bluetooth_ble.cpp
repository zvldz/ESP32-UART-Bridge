#include "bluetooth_ble.h"

#if defined(BLE_ENABLED)

#include "../logging.h"
#include "../diagnostics.h"
#include "../circular_buffer.h"
#include "../device_stats.h"
#include "nvs_flash.h"

// TEMP-DIAG BEGIN - IDF 6 BLE internal-memory investigation (2026-11-30). REMOVE when done
// Snapshots are stored and printed together when a client connects: at boot the
// network log is not up yet and early lines are dropped
#include "esp_heap_caps.h"
struct TempDiagHeapSnap { const char* stage; uint32_t freeB, largest, minB; };
static TempDiagHeapSnap tempDiagSnaps[10];
static int tempDiagSnapCount = 0;
static void tempDiagBleHeap(const char* stage) {
    if (tempDiagSnapCount < 10) {
        tempDiagSnaps[tempDiagSnapCount++] = {stage,
            (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
            (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
            (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)};
    }
}
static void tempDiagBleDump() {
    for (int i = 0; i < tempDiagSnapCount; i++) {
        log_msg(LOG_WARNING, "TEMP-DIAG BLE heap #%d [%s]: internal free=%u largest=%u min=%u", i,
                tempDiagSnaps[i].stage, (unsigned)tempDiagSnaps[i].freeB,
                (unsigned)tempDiagSnaps[i].largest, (unsigned)tempDiagSnaps[i].minB);
    }
}
// TEMP-DIAG END

// initArduino() releases the BLE controller memory before setup() unless
// bleInUse() returns true. The weak default is true only when the Arduino BLE
// library is linked; this project uses NimBLE directly, so without the override
// the controller later starts on freed memory ("HLI Magic mismatch", interrupt
// watchdog reset at boot). Same on ESP32 and ESP32-S3
extern "C" bool bleInUse() { return true; }

// ESP-IDF NimBLE includes
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "store/config/ble_store_config.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

// GATT service definitions (in C file for NimBLE compatibility)
#include "bluetooth_ble_gatt.h"

// Not declared in public header, but required for NVS bond persistence
// (same approach as official ESP-IDF bleprph example)
extern "C" void ble_store_config_init(void);

// Global instance
BluetoothBLE* bluetoothBLE = nullptr;

// Forward declarations for NimBLE callbacks
static int ble_gap_event_handler(struct ble_gap_event* event, void* arg);
static void ble_on_sync(void);
static void ble_on_reset(int reason);
static void ble_host_task(void* param);

// C callback wrapper for RX data
static void ble_rx_callback_wrapper(const uint8_t* data, size_t len) {
    if (bluetoothBLE) {
        bluetoothBLE->onRxData(data, len);
    }
}

// GAP event handler
static int ble_gap_event_handler(struct ble_gap_event* event, void* arg) {
    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT:
            log_msg(LOG_INFO, "BLE: Connect event, status=%d, handle=%d",
                    event->connect.status, event->connect.conn_handle);
            if (event->connect.status == 0) {
                // Log connection parameters for debugging
                struct ble_gap_conn_desc desc;
                if (ble_gap_conn_find(event->connect.conn_handle, &desc) == 0) {
                    log_msg(LOG_INFO, "BLE: Conn params: itvl=%d latency=%d timeout=%d",
                            desc.conn_itvl, desc.conn_latency, desc.supervision_timeout);
                    log_msg(LOG_INFO, "BLE: Peer addr type=%d, encrypted=%d authenticated=%d",
                            desc.peer_id_addr.type, desc.sec_state.encrypted,
                            desc.sec_state.authenticated);
                }
                if (bluetoothBLE) {
                    bluetoothBLE->onConnect(event->connect.conn_handle);
                }
                tempDiagBleHeap("connected");  // TEMP-DIAG
                tempDiagBleDump();  // TEMP-DIAG

                // Pairing handled automatically by NimBLE when client accesses ENC characteristics
            } else {
                // Connection failed, restart advertising
                ble_on_sync();
            }
            break;

        case BLE_GAP_EVENT_DISCONNECT:
            log_msg(LOG_INFO, "BLE: Disconnect, reason=%d", event->disconnect.reason);
            if (bluetoothBLE) {
                bluetoothBLE->onDisconnect(event->disconnect.conn.conn_handle,
                                           event->disconnect.reason);
            }
            // Restart advertising
            ble_on_sync();
            break;

        case BLE_GAP_EVENT_ADV_COMPLETE:
            // Advertising finished, restart if not connected
            if (bluetoothBLE && !bluetoothBLE->isConnected()) {
                ble_on_sync();
            }
            break;

        case BLE_GAP_EVENT_SUBSCRIBE:
            log_msg(LOG_INFO, "BLE: Subscribe, handle=%d, cur_notify=%d",
                    event->subscribe.attr_handle, event->subscribe.cur_notify);
            break;

        case BLE_GAP_EVENT_MTU:
            log_msg(LOG_INFO, "BLE: MTU update, handle=%d, mtu=%d",
                    event->mtu.conn_handle, event->mtu.value);
            break;

        case BLE_GAP_EVENT_CONN_UPDATE: {
            struct ble_gap_conn_desc udesc;
            if (ble_gap_conn_find(event->conn_update.conn_handle, &udesc) == 0) {
                log_msg(LOG_INFO, "BLE: Conn update, status=%d, itvl=%d latency=%d timeout=%d",
                        event->conn_update.status, udesc.conn_itvl,
                        udesc.conn_latency, udesc.supervision_timeout);

            } else {
                log_msg(LOG_INFO, "BLE: Conn update, status=%d", event->conn_update.status);
            }
            break;
        }

        case BLE_GAP_EVENT_CONN_UPDATE_REQ:
            // Log peer's requested connection parameters
            log_msg(LOG_INFO, "BLE: Conn update REQ from peer: itvl=%d-%d latency=%d timeout=%d",
                    event->conn_update_req.peer_params->itvl_min,
                    event->conn_update_req.peer_params->itvl_max,
                    event->conn_update_req.peer_params->latency,
                    event->conn_update_req.peer_params->supervision_timeout);
            // Accept peer's parameters as-is
            break;

        case BLE_GAP_EVENT_NOTIFY_TX:
            log_msg(LOG_DEBUG, "BLE: Notify TX, status=%d, handle=%d",
                    event->notify_tx.status, event->notify_tx.attr_handle);
            break;

        case BLE_GAP_EVENT_ENC_CHANGE:
            log_msg(LOG_INFO, "BLE: Encryption change, status=%d", event->enc_change.status);
            break;

        case BLE_GAP_EVENT_PASSKEY_ACTION: {
            // Just Works: no user interaction needed, but handle if triggered
            struct ble_sm_io pkey = {0};
            pkey.action = event->passkey.params.action;
            log_msg(LOG_DEBUG, "BLE: Passkey action=%d (unexpected for Just Works)", pkey.action);

            if (pkey.action == BLE_SM_IOACT_NUMCMP) {
                pkey.numcmp_accept = 1;
                ble_sm_inject_io(event->passkey.conn_handle, &pkey);
            }
            break;
        }

        case BLE_GAP_EVENT_REPEAT_PAIRING: {
            // Already bonded device wants to re-pair — delete old bond and allow
            // (only when the connection still exists - desc is not filled otherwise)
            struct ble_gap_conn_desc desc;
            if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) != 0) {
                return BLE_GAP_REPEAT_PAIRING_IGNORE;
            }
            ble_store_util_delete_peer(&desc.peer_id_addr);
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }

        default:
            log_msg(LOG_INFO, "BLE: Unhandled GAP event type=%d", event->type);
            break;
    }
    return 0;
}

// Start advertising
static void ble_advertise(void) {
    struct ble_gap_adv_params adv_params;
    struct ble_hs_adv_fields fields;
    int rc;

    memset(&fields, 0, sizeof(fields));

    // Flags: general discoverable, BR/EDR not supported
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;

    // Include TX power level
    fields.tx_pwr_lvl_is_present = 1;
    fields.tx_pwr_lvl = BLE_HS_ADV_TX_PWR_LVL_AUTO;

    // Include device name
    const char* name = ble_svc_gap_device_name();
    fields.name = (uint8_t*)name;
    fields.name_len = strlen(name);
    fields.name_is_complete = 1;

    rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        return;
    }

    // Advertising parameters
    memset(&adv_params, 0, sizeof(adv_params));
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;  // Undirected connectable
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;  // General discoverable
    // Units of 0.625 ms. WiFi and BLE share one radio: advertising every
    // 20-40 ms starved WiFi (large frames dropped in AP mode, web UI timeouts).
    // Advertising runs only while no client is connected; 100-150 ms keeps
    // discovery quick
    adv_params.itvl_min = 0xA0;  // 100ms
    adv_params.itvl_max = 0xF0;  // 150ms

    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER,
                           &adv_params, ble_gap_event_handler, NULL);
    log_msg(LOG_DEBUG, "BLE: adv_start rc=%d", rc);
    tempDiagBleHeap("after adv_start");  // TEMP-DIAG
}

// Called when BLE host syncs with controller
static void ble_on_sync(void) {
    log_msg(LOG_DEBUG, "BLE: ble_on_sync() called");
    tempDiagBleHeap("on_sync");  // TEMP-DIAG

    // Log bond count restored from NVS
    int bond_count = 0;
    ble_store_util_count(BLE_STORE_OBJ_TYPE_OUR_SEC, &bond_count);
    log_msg(LOG_INFO, "BLE: on_sync, %d bonds in NVS", bond_count);

    // Infer best address type to use
    uint8_t own_addr_type;
    int rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (rc != 0) {
        return;
    }

    // Start advertising
    ble_advertise();
}

// Called on BLE host reset
static void ble_on_reset(int reason) {
    log_msg(LOG_WARNING, "BLE: on_reset reason=%d", reason);
}

// NimBLE host task
static void ble_host_task(void* param) {
    (void)param;
    nimble_port_run();  // This returns only when nimble_port_stop() is called
    nimble_port_freertos_deinit();
}

// ============================================================================
// BluetoothBLE class implementation
// ============================================================================

BluetoothBLE::BluetoothBLE() {
    memset(deviceName, 0, sizeof(deviceName));
}

BluetoothBLE::~BluetoothBLE() {
    deinit();
}

bool BluetoothBLE::init(const char* name) {
    if (initialized) {
        log_msg(LOG_WARNING, "BLE: Already initialized");
        return true;
    }

    strncpy(deviceName, name, sizeof(deviceName) - 1);
    log_msg(LOG_INFO, "BLE: Initializing, name=%s", deviceName);
    tempDiagBleHeap("init start");  // TEMP-DIAG

    // Ensure NVS is initialized (required for NimBLE bonding storage)
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        ret = nvs_flash_init();
    }
    if (ret != ESP_OK) {
        log_msg(LOG_ERROR, "BLE: NVS init failed, err=%d", ret);
        return false;
    }
    log_msg(LOG_INFO, "BLE: NVS ok, target=%s", CONFIG_IDF_TARGET);

    // The bleInUse() override above keeps the controller memory; nimble_port_init()
    // initializes the controller itself

    // Initialize NimBLE (handles controller init internally)
    ret = nimble_port_init();
    log_msg(LOG_INFO, "BLE: nimble_port_init ret=%d", ret);
    tempDiagBleHeap("after nimble_port_init (controller + host)");  // TEMP-DIAG
    if (ret != ESP_OK) {
        log_msg(LOG_ERROR, "BLE: nimble_port_init failed, err=%d", ret);
        return false;
    }

    // Configure host callbacks
    ble_hs_cfg.sync_cb = ble_on_sync;
    ble_hs_cfg.reset_cb = ble_on_reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    // Security Manager: Just Works pairing with bonding and encryption
    // No PIN prompt — pairing is automatic, keys stored in NVS
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    // Initialize GAP and GATT services
    ble_svc_gap_init();
    ble_svc_gatt_init();

    // Set device name
    ble_svc_gap_device_name_set(deviceName);

    // Set RX callback before registering services
    ble_gatt_set_rx_callback(ble_rx_callback_wrapper);

    // Register custom GATT services (defined in bluetooth_ble_gatt.c)
    int rc = ble_gatts_count_cfg(gatt_svr_svcs);
    if (rc != 0) {
        log_msg(LOG_ERROR, "BLE: ble_gatts_count_cfg failed, rc=%d", rc);
        return false;
    }

    rc = ble_gatts_add_svcs(gatt_svr_svcs);
    if (rc != 0) {
        log_msg(LOG_ERROR, "BLE: ble_gatts_add_svcs failed, rc=%d", rc);
        return false;
    }

    // Initialize NVS bond persistence and register storage callbacks
    // (restores saved bonds from NVS and sets read/write/delete callbacks)
    ble_store_config_init();
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    tempDiagBleHeap("after GATT + bond store");  // TEMP-DIAG
    // Start NimBLE host task
    nimble_port_freertos_init(ble_host_task);
    tempDiagBleHeap("after host task start");  // TEMP-DIAG
    log_msg(LOG_DEBUG, "BLE: nimble_port_freertos_init done");

    initialized = true;
    log_msg(LOG_INFO, "BLE: init() completed");

    return true;
}

void BluetoothBLE::deinit() {
    if (!initialized) return;

    log_msg(LOG_INFO, "BLE: Shutting down");

    // Stop advertising
    ble_gap_adv_stop();

    // Stop NimBLE host
    nimble_port_stop();

    // Deinit NimBLE
    nimble_port_deinit();

    initialized = false;
    connected = false;
    connHandle = 0;
}

void BluetoothBLE::onConnect(uint16_t handle) {
    connHandle = handle;
    connected = true;
}

void BluetoothBLE::onDisconnect(uint16_t handle, int reason) {
    (void)handle;
    (void)reason;
    connected = false;
    connHandle = 0;
}

void BluetoothBLE::onRxData(const uint8_t* data, size_t len) {
    rxBytes += len;
    g_deviceStats.device5.rxBytes.fetch_add(len, std::memory_order_relaxed);

    // Use external buffer if set (pipeline integration)
    if (externalInputBuffer) {
        size_t free = externalInputBuffer->freeSpace();
        if (free < len) {
            // FIFO eviction - discard oldest data to make room (generation-bumping
            // variant: the pipeline reader detects and discards a torn parse)
            externalInputBuffer->evictOldest(len - free);
        }
        externalInputBuffer->write(data, len);
        return;
    }

    // Fallback: internal circular buffer
    for (size_t i = 0; i < len; i++) {
        size_t nextHead = (rxHead + 1) % BLE_RX_BUFFER_SIZE;
        if (nextHead != rxTail) {  // Not full
            rxBuffer[rxHead] = data[i];
            rxHead = nextHead;
        } else {
            // log_msg(LOG_WARNING, "BLE: RX buffer full, dropped %zu bytes", len - i);
            break;
        }
    }
}

size_t BluetoothBLE::write(const uint8_t* data, size_t len) {
    // The TX attribute handle is assigned by ble_gatts_start() on the NimBLE
    // host task: read it here rather than copying it once in init(), which
    // would race the host task if it ever ran in parallel (another core)
    uint16_t txAttrHandle = g_nus_tx_attr_handle;
    if (!initialized || !connected || txAttrHandle == 0) return 0;

    // Chunk to the MTU negotiated for this connection: NimBLE silently
    // truncates a notification longer than ATT_MTU-3 and still reports
    // success. 23 (payload 20) if the client never exchanged MTU.
    uint16_t mtu = ble_att_mtu(connHandle);
    if (mtu <= 3) return 0;  // 0 = connection already gone
    size_t maxChunk = min((size_t)(mtu - 3), (size_t)BLE_TX_MTU_SIZE);

    size_t totalSent = 0;

    // Send in chunks respecting MTU
    while (totalSent < len) {
        size_t chunkSize = min(len - totalSent, maxChunk);

        struct os_mbuf* om = ble_hs_mbuf_from_flat(data + totalSent, chunkSize);
        if (om == NULL) {
            // log_msg(LOG_ERROR, "BLE: Failed to allocate mbuf");
            break;
        }

        int rc = ble_gatts_notify_custom(connHandle, txAttrHandle, om);
        if (rc != 0) {
            // log_msg(LOG_ERROR, "BLE: Notify failed, rc=%d", rc);
            break;
        }

        totalSent += chunkSize;
        txBytes += chunkSize;
    }

    return totalSent;
}

size_t BluetoothBLE::write(const char* str) {
    return write((const uint8_t*)str, strlen(str));
}

void BluetoothBLE::flush() {
    // Notifications are sent immediately, nothing to flush
}

size_t BluetoothBLE::available() {
    if (rxHead >= rxTail) {
        return rxHead - rxTail;
    } else {
        return BLE_RX_BUFFER_SIZE - rxTail + rxHead;
    }
}

size_t BluetoothBLE::read(uint8_t* buffer, size_t maxLen) {
    size_t count = 0;
    while (count < maxLen && rxTail != rxHead) {
        buffer[count++] = rxBuffer[rxTail];
        rxTail = (rxTail + 1) % BLE_RX_BUFFER_SIZE;
    }
    return count;
}

int BluetoothBLE::read() {
    if (rxTail == rxHead) return -1;  // Empty

    uint8_t byte = rxBuffer[rxTail];
    rxTail = (rxTail + 1) % BLE_RX_BUFFER_SIZE;
    return byte;
}

#endif // BLE_ENABLED
