// Event group stub for native tests (only the handle type is referenced)
#ifndef NATIVE_STUB_EVENT_GROUPS_H
#define NATIVE_STUB_EVENT_GROUPS_H
#include "FreeRTOS.h"
typedef void* EventGroupHandle_t;
#ifndef BIT0
#define BIT0 (1u << 0)
#endif
#endif
