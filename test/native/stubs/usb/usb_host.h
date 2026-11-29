// ESP-IDF USB Host stub for native host tests: a fake controller that keeps
// submitted transfers "in flight" until the test completes them, retires them
// on endpoint flush (CANCELED callback delivered by client_handle_events) and
// counts transfers freed while the controller still owns them.
#ifndef NATIVE_STUB_USB_HOST_H
#define NATIVE_STUB_USB_HOST_H

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>
#include "esp_err.h"
#include "usb/usb_types_ch9.h"

#define ESP_INTR_FLAG_LEVEL1 (1 << 1)

typedef void* usb_device_handle_t;
typedef void* usb_host_client_handle_t;

typedef enum {
    USB_TRANSFER_STATUS_COMPLETED, USB_TRANSFER_STATUS_ERROR, USB_TRANSFER_STATUS_TIMED_OUT,
    USB_TRANSFER_STATUS_CANCELED, USB_TRANSFER_STATUS_STALL, USB_TRANSFER_STATUS_OVERFLOW,
    USB_TRANSFER_STATUS_SKIPPED, USB_TRANSFER_STATUS_NO_DEVICE
} usb_transfer_status_t;

struct usb_transfer_s;
typedef struct usb_transfer_s usb_transfer_t;
typedef void (*usb_transfer_cb_t)(usb_transfer_t* transfer);

struct usb_transfer_s {
    uint8_t* data_buffer;
    size_t data_buffer_size;
    int num_bytes;
    int actual_num_bytes;
    uint32_t flags;
    usb_device_handle_t device_handle;
    uint8_t bEndpointAddress;
    usb_transfer_status_t status;
    uint32_t timeout_ms;
    usb_transfer_cb_t callback;
    void* context;
};

typedef struct {
    bool skip_phy_setup;
    int intr_flags;
} usb_host_config_t;

typedef enum { USB_HOST_CLIENT_EVENT_NEW_DEV, USB_HOST_CLIENT_EVENT_DEV_GONE } usb_host_client_event_t;

typedef struct {
    usb_host_client_event_t event;
    union {
        struct { uint8_t address; } new_dev;
        struct { usb_device_handle_t dev_hdl; } dev_gone;
    };
} usb_host_client_event_msg_t;

typedef void (*usb_host_client_event_cb_t)(const usb_host_client_event_msg_t* event_msg, void* arg);

typedef struct {
    bool is_synchronous;
    int max_num_event_msg;
    struct {
        usb_host_client_event_cb_t client_event_callback;
        void* callback_arg;
    } async;
} usb_host_client_config_t;

typedef struct { uint8_t dev_addr; } usb_device_info_t;

struct FakeUsbHost {
    std::vector<usb_transfer_t*> in_flight;   // Owned by the controller
    std::vector<usb_transfer_t*> retired;     // Flushed, CANCELED callback not delivered yet
    std::vector<std::string> calls;           // Endpoint commands, opens, closes
    std::vector<uint8_t> config;              // Active configuration descriptor
    int submit_fail = 0;                      // Next N submits fail
    int clear_fail = 0;                       // Next N endpoint clears fail
    int opens = 0;
    int freed_in_flight = 0;                  // A use-after-free on real hardware
    int alive = 0;                            // Allocated, not freed

    bool owned(usb_transfer_t* t) const {
        return std::find(in_flight.begin(), in_flight.end(), t) != in_flight.end() ||
               std::find(retired.begin(), retired.end(), t) != retired.end();
    }
    void log(const char* what, int arg) { calls.push_back(std::string(what) + " " + std::to_string(arg)); }
    int count(const std::string& call) const { return (int)std::count(calls.begin(), calls.end(), call); }
};
inline FakeUsbHost& fake_usb() { static FakeUsbHost f; return f; }

// Test helper: the controller finishes an in-flight transfer
inline void fake_usb_complete(usb_transfer_t* t, usb_transfer_status_t status, int bytes = 0) {
    auto& f = fake_usb();
    auto it = std::find(f.in_flight.begin(), f.in_flight.end(), t);
    if (it == f.in_flight.end()) return;
    f.in_flight.erase(it);
    t->status = status;
    t->actual_num_bytes = bytes;
    if (t->callback) t->callback(t);
}

inline esp_err_t usb_host_install(const usb_host_config_t*) { return ESP_OK; }
inline esp_err_t usb_host_uninstall() { return ESP_OK; }
inline esp_err_t usb_host_client_register(const usb_host_client_config_t*, usb_host_client_handle_t* h) { *h = (void*)0x10; return ESP_OK; }
inline esp_err_t usb_host_client_deregister(usb_host_client_handle_t) { return ESP_OK; }
inline esp_err_t usb_host_lib_handle_events(uint32_t, uint32_t* flags) { if (flags) *flags = 0; return ESP_ERR_TIMEOUT; }
inline esp_err_t usb_host_device_addr_list_fill(int, uint8_t*, int* num) { *num = 0; return ESP_OK; }

// Delivers the callbacks of flushed transfers
inline esp_err_t usb_host_client_handle_events(usb_host_client_handle_t, uint32_t) {
    auto& f = fake_usb();
    if (f.retired.empty()) return ESP_ERR_TIMEOUT;
    std::vector<usb_transfer_t*> done;
    done.swap(f.retired);
    for (usb_transfer_t* t : done) {
        t->status = USB_TRANSFER_STATUS_CANCELED;
        t->actual_num_bytes = 0;
        if (t->callback) t->callback(t);
    }
    return ESP_OK;
}

inline esp_err_t usb_host_device_open(usb_host_client_handle_t, uint8_t addr, usb_device_handle_t* dev) {
    auto& f = fake_usb();
    f.opens++;
    f.log("open", addr);
    *dev = (usb_device_handle_t)(uintptr_t)(0x1000 + f.opens);
    return ESP_OK;
}
inline esp_err_t usb_host_device_close(usb_host_client_handle_t, usb_device_handle_t) { fake_usb().log("close", 0); return ESP_OK; }
inline esp_err_t usb_host_device_info(usb_device_handle_t, usb_device_info_t* info) { info->dev_addr = 1; return ESP_OK; }
inline esp_err_t usb_host_get_device_descriptor(usb_device_handle_t, const usb_device_desc_t** desc) {
    static usb_device_desc_t d = {18, 1, 0x0200, 2, 0, 0, 64, 0x1209, 0x5741, 0x0100, 1, 2, 3, 1};
    *desc = &d;
    return ESP_OK;
}
inline esp_err_t usb_host_get_active_config_descriptor(usb_device_handle_t, const usb_config_desc_t** desc) {
    *desc = (const usb_config_desc_t*)fake_usb().config.data();
    return ESP_OK;
}
inline esp_err_t usb_host_interface_claim(usb_host_client_handle_t, usb_device_handle_t, uint8_t num, uint8_t) { fake_usb().log("claim", num); return ESP_OK; }
inline esp_err_t usb_host_interface_release(usb_host_client_handle_t, usb_device_handle_t, uint8_t num) { fake_usb().log("release", num); return ESP_OK; }

inline esp_err_t usb_host_transfer_alloc(size_t size, int, usb_transfer_t** out) {
    usb_transfer_t* t = (usb_transfer_t*)calloc(1, sizeof(usb_transfer_t));
    t->data_buffer = (uint8_t*)calloc(1, size);
    t->data_buffer_size = size;
    fake_usb().alive++;
    *out = t;
    return ESP_OK;
}
inline esp_err_t usb_host_transfer_free(usb_transfer_t* t) {
    auto& f = fake_usb();
    if (!t) return ESP_OK;
    if (f.owned(t)) {
        f.freed_in_flight++;
        f.in_flight.erase(std::remove(f.in_flight.begin(), f.in_flight.end(), t), f.in_flight.end());
        f.retired.erase(std::remove(f.retired.begin(), f.retired.end(), t), f.retired.end());
    }
    f.alive--;
    free(t->data_buffer);
    free(t);
    return ESP_OK;
}
inline esp_err_t usb_host_transfer_submit(usb_transfer_t* t) {
    auto& f = fake_usb();
    if (f.submit_fail > 0) { f.submit_fail--; return ESP_FAIL; }
    if (f.owned(t)) return ESP_ERR_INVALID_STATE;
    f.in_flight.push_back(t);
    return ESP_OK;
}

inline esp_err_t usb_host_endpoint_halt(usb_device_handle_t, uint8_t ep) { fake_usb().log("halt", ep); return ESP_OK; }
inline esp_err_t usb_host_endpoint_flush(usb_device_handle_t, uint8_t ep) {
    auto& f = fake_usb();
    f.log("flush", ep);
    for (auto it = f.in_flight.begin(); it != f.in_flight.end();) {
        if ((*it)->bEndpointAddress == ep) { f.retired.push_back(*it); it = f.in_flight.erase(it); }
        else ++it;
    }
    return ESP_OK;
}
inline esp_err_t usb_host_endpoint_clear(usb_device_handle_t, uint8_t ep) {
    auto& f = fake_usb();
    f.log("clear", ep);
    if (f.clear_fail > 0) { f.clear_fail--; return ESP_FAIL; }
    return ESP_OK;
}

#endif
