// Task API stub: native tests never create tasks.
#ifndef NATIVE_STUB_TASK_H
#define NATIVE_STUB_TASK_H

#include "FreeRTOS.h"

typedef void* TaskHandle_t;
typedef void (*TaskFunction_t)(void*);

inline BaseType_t xPortGetCoreID() { return 0; }
inline void vTaskDelay(TickType_t ticks) { (void)ticks; }
inline void vTaskDelete(TaskHandle_t task) { (void)task; }
inline void vTaskSuspend(TaskHandle_t task) { (void)task; }
inline void vTaskResume(TaskHandle_t task) { (void)task; }

inline BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char* name,
                                          uint32_t stack, void* arg, UBaseType_t prio,
                                          TaskHandle_t* handle, BaseType_t core) {
    (void)fn; (void)name; (void)stack; (void)arg; (void)prio; (void)core;
    if (handle) *handle = nullptr;
    return pdFAIL;  // Tests must not rely on real tasks
}

#endif // NATIVE_STUB_TASK_H
