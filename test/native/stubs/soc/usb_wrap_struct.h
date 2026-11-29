// USB wrapper register block stub for native host tests: plain memory
#ifndef NATIVE_STUB_USB_WRAP_STRUCT_H
#define NATIVE_STUB_USB_WRAP_STRUCT_H

#include <cstdint>

typedef struct {
    struct {
        uint32_t pad_pull_override, dp_pullup, dp_pulldown, dm_pullup, dm_pulldown, vrefh, vrefl;
    } otg_conf;
} usb_wrap_dev_t;
inline usb_wrap_dev_t USB_WRAP;

#endif
