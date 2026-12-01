#include "system_utils.h"
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"
#include <Arduino.h>

#ifdef CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED
   #include "hal/usb_serial_jtag_ll.h"
   #include "soc/usb_serial_jtag_reg.h"
   #include "soc/usb_serial_jtag_struct.h"
#endif

// Disable brownout detector
// This function is called before setup() using __attribute__((constructor))
void disableBrownout() {
    uint32_t val = READ_PERI_REG(RTC_CNTL_BROWN_OUT_REG);
    val &= ~(1 << 27);  // RTC_CNTL_BROWN_OUT_ENA
    WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, val);
}

// Disable USB Serial/JTAG interrupts to prevent spurious resets
// NOTE: the USB pad is intentionally left enabled. Disabling it here made the
// PC lose the COM port on every boot, and since opening the port resets the
// S3, a terminal could never stay connected (open -> reset -> port vanishes).
void disableUsbJtagInterrupts() {
    #ifdef CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED
        usb_serial_jtag_ll_disable_intr_mask(0xFFFFFFFF);
    #endif
}

// Clear serial buffer from bootloader messages
void clearBootloaderSerialBuffer() {
    Serial.begin(115200);
    vTaskDelay(pdMS_TO_TICKS(100));
    while (Serial.available()) Serial.read();
    Serial.flush();
#if defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
    // S3 native USB: keep Serial running. Serial.end() pulls D+/D- low and the
    // PC drops the COM port, breaking any terminal that was already open.
#else
    // MiniKit (UART0): end() so buffer sizes can be set before the next begin()
    Serial.end();
    vTaskDelay(pdMS_TO_TICKS(100));
#endif
}

// Hand the USB PHY over from USB Serial/JTAG to USB OTG (Host mode)
void releaseUsbSerialJtag() {
#if defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
    Serial.end();
    #ifdef CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED
        USB_SERIAL_JTAG.conf0.usb_pad_enable = 0;
    #endif
    vTaskDelay(pdMS_TO_TICKS(100));
#endif
}
