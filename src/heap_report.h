#ifndef HEAP_REPORT_H
#define HEAP_REPORT_H

#include <ArduinoJson.h>

// Memory report for GET /api/heap: free internal RAM recorded at named boot
// stages (with how much each stage took), the current heap state and the free
// stack of the main tasks. Works in production builds: the checkpoints are a
// few heap_caps calls each.

// Record the heap state at a boot stage. label must be a string literal.
// Called from setup() / loop() only; later calls beyond the table are ignored
void heapCheckpoint(const char* label);

// Checkpoints after boot ("running 10 s", "running 60 s"); call from loop()
void heapCheckpointLate();

// Fill doc with the current heap, the checkpoints and task stack headroom
void heapReportToJson(JsonDocument& doc);

#endif // HEAP_REPORT_H
