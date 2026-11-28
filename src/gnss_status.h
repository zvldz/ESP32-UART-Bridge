#pragma once
// GNSS status sniffer for Device 1 (UART Bridge) data:
// picks Quectel $PQTMJAMMINGSTATUS sentences out of the stream without altering it.
#include <stddef.h>
#include <stdint.h>

// How long a received jamming status stays valid (module outputs it once per N fixes)
#define GNSS_JAM_STATUS_TIMEOUT_MS 5000

// Feed raw bytes received from Device 1 (called from the UART bridge task)
void gnssStatusFeed(const uint8_t* data, size_t len);

// Last valid $PQTMJAMMINGSTATUS <Status> (0 = unknown, 1 = OK, 2 = warning, 3 = critical),
// or -1 if none was received within GNSS_JAM_STATUS_TIMEOUT_MS
int gnssJammingStatus();
