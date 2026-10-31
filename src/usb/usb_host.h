#ifndef USB_HOST_H
#define USB_HOST_H

// USB Host is only available on ESP32-S3 (not on WROOM/MiniKit)
#if !defined(BOARD_MINIKIT_ESP32)

#include "usb_base.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "usb/usb_host.h"
#include "usb/usb_types_ch9.h"

// USB Host configuration constants
#define USB_HOST_PRIORITY 20
#define USB_HOST_STACK_SIZE 4096
#define USB_CDC_DATA_INTERFACE_CLASS 0x0A
#define USB_TRANSFER_SIZE 64
#define USB_HOST_TASK_CORE 0
#define USB_HOST_TASK_NAME "USB_Host_Task"

/**
 * USB Host implementation using ESP-IDF
 * Provides CDC ACM device communication through USB Host stack
 */
class UsbHost : public UsbBase {
private:
    // USB device management
    usb_device_handle_t device_handle;
    uint8_t interface_num;
    usb_host_client_handle_t client_handle;
    
    // USB endpoints
    uint8_t bulk_in_endpoint;      // IN endpoint address
    uint8_t bulk_out_endpoint;     // OUT endpoint address
    usb_transfer_t* in_transfer;   // IN transfer structure
    usb_transfer_t* out_transfer;  // OUT transfer structure

    // Transfer state tracking
    volatile bool out_transfer_busy;  // Track if OUT transfer is in progress

    // Halted-pipe recovery: a transfer error halts the pipe while the device
    // stays attached; the callbacks set the flags, the host task recovers
    volatile bool in_recovery_needed;
    volatile bool out_recovery_needed;
    uint8_t recovery_attempts;
    uint32_t next_recovery_ms;
    uint8_t current_device_address;  // To re-open the device if recovery fails
    static constexpr uint8_t USB_RECOVERY_MAX_ATTEMPTS = 5;
    static constexpr uint32_t USB_RECOVERY_RETRY_MS = 100;

    // Static instance for callbacks
    static UsbHost* instance;

public:
    explicit UsbHost(uint32_t baudrate);
    ~UsbHost();
    
    // UsbBase interface implementation
    void init() override;
    void end() override;

protected:
    void flushHardware() override;

private:
    // Device management methods
    bool openDevice(uint8_t device_address);
    bool getDeviceInfo();
    bool findCDCInterface(const usb_config_desc_t* config_desc);
    bool findBulkEndpoints(const usb_config_desc_t* config_desc, const uint8_t* interface_desc, int start_offset);
    bool claimInterface();
    bool setupTransfers();
    void closeDevice();
    
    // Event handling methods
    void handleDeviceConnection(uint8_t device_address);
    void handleDeviceDisconnection();
    
    // Halted-pipe recovery (host task only)
    void processRecovery();
    bool recoverEndpoint(uint8_t endpoint_address);
    void resetRecovery();

    // Transfer management methods  
    void transmitPendingData();
    bool submitInTransfer();
    bool submitOutTransfer(const uint8_t* data, size_t length);
    
    // Static callback methods
    static void usbHostTask(void* parameter);
    static void clientEventCallback(const usb_host_client_event_msg_t* event_msg, void* arg);
    static void inTransferCallback(usb_transfer_t* transfer);
    static void outTransferCallback(usb_transfer_t* transfer);
    
    // Cleanup methods
    void cleanup();
};

// Factory function declaration
UsbInterface* createUsbHost(uint32_t baudrate);

#endif // !defined(BOARD_MINIKIT_ESP32)

#endif // USB_HOST_H