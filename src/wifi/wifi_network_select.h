#ifndef WIFI_NETWORK_SELECT_H
#define WIFI_NETWORK_SELECT_H

// Choice of the configured network to connect to after a scan. Pure logic,
// no ESP-IDF dependencies (covered by native tests).
//
// Candidates are configured networks seen in the scan and not marked
// wrong-password. They are tried in priority order (index order); a
// network that used up its attempts (retryCount >= maxRetries) is skipped
// so the next one gets its turn. When every candidate has used up its
// attempts, a new round starts: their counters are reset and priority
// order applies again.
//
// Returns the network index, or -1 if there is no candidate.
inline int wifiSelectNetwork(const bool* configured, const bool* visible, const bool* authFailed,
                             int* retryCount, int count, int maxRetries) {
    int firstCandidate = -1;
    for (int i = 0; i < count; i++) {
        if (!configured[i] || !visible[i] || authFailed[i]) continue;
        if (firstCandidate < 0) firstCandidate = i;
        if (retryCount[i] < maxRetries) return i;
    }

    if (firstCandidate < 0) return -1;

    // All candidates exhausted - next round
    for (int i = 0; i < count; i++) {
        if (!authFailed[i]) retryCount[i] = 0;
    }
    return firstCandidate;
}

#endif // WIFI_NETWORK_SELECT_H
