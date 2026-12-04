// Minimal FreeRTOS stub for native host tests: single-threaded, so critical
// sections and mutexes are no-ops that always succeed.
#ifndef NATIVE_STUB_FREERTOS_H
#define NATIVE_STUB_FREERTOS_H

#include <cstdint>

typedef int BaseType_t;
typedef unsigned int UBaseType_t;
typedef uint32_t TickType_t;

#define pdTRUE  ((BaseType_t)1)
#define pdFALSE ((BaseType_t)0)
#define pdPASS  pdTRUE
#define pdFAIL  pdFALSE

#define portMAX_DELAY ((TickType_t)0xFFFFFFFFu)
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define portTICK_PERIOD_MS 1

#define configMAX_PRIORITIES 25

typedef struct { int owned; } portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED {0}
#define portENTER_CRITICAL(mux) ((void)(mux))
#define portEXIT_CRITICAL(mux) ((void)(mux))
#define portENTER_CRITICAL_ISR(mux) ((void)(mux))
#define portEXIT_CRITICAL_ISR(mux) ((void)(mux))
#define portMUX_INITIALIZE(mux) ((mux)->owned = 0)

typedef void* EventGroupHandle_t;
#ifndef BIT0
#define BIT0 (1u << 0)
#endif

#endif // NATIVE_STUB_FREERTOS_H
