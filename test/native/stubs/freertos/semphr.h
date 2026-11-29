// Mutex/semaphore stub: tests are single-threaded, takes always succeed.
// test_sem_fail_takes(n) makes the next n takes fail - for timeout-path tests.
#ifndef NATIVE_STUB_SEMPHR_H
#define NATIVE_STUB_SEMPHR_H

#include "FreeRTOS.h"

typedef void* SemaphoreHandle_t;

SemaphoreHandle_t xSemaphoreCreateMutex();
void vSemaphoreDelete(SemaphoreHandle_t sem);
BaseType_t xSemaphoreTake(SemaphoreHandle_t sem, TickType_t timeout);
BaseType_t xSemaphoreGive(SemaphoreHandle_t sem);
void test_sem_fail_takes(int count);
void test_sem_track_ownership(bool on);  // Distinct mutexes, a held one cannot be taken

#endif // NATIVE_STUB_SEMPHR_H
