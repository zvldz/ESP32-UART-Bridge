#pragma once
// Boot-stage internal RAM checkpoints + /api/heap report (diagnostics)
#include <ArduinoJson.h>

// Record free internal heap at a named boot stage (label must be a string literal)
void heapCheckpoint(const char* label);

// Fill doc with checkpoints, current heap state and task stack watermarks
void heapReportToJson(JsonDocument& doc);

// Compact plain-text report part (small enough for one TCP segment when RAM is tight):
// part 0 = current heap, 1 = checkpoints, 2 = task stacks
String heapReportText(int part);
