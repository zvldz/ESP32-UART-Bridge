#pragma once
// Device 1 (UART Bridge) command helpers shared by the web API and auto-send logic.
#include <Arduino.h>

// Send text to Device 1 UART line by line: lines are trimmed, empty ones skipped,
// "*XX" NMEA checksum appended to "$..."/"!..." lines without one, or filled in
// after a bare trailing '*' (if autoChecksum),
// CR+LF appended. Returns lines sent, or -1 if UART1 TX is unavailable.
int sendUartLines(const String& text, bool autoChecksum);

// Trim lines, drop empty ones, join with '\n'
String normalizeCommands(const String& text);

// Auto-send After connect commands when the bridged device (re)connects:
// first data from Device 1 after boot, or data resuming after a silence.
// Call regularly from the main loop.
void afterConnectProcess();

// millis() of the last automatic After connect send (0 = never)
uint32_t afterConnectLastAutoMs();
