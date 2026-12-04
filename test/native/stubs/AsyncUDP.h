// AsyncUDP stub: records every datagram so tests can assert what would have
// gone on the air (sizes and contents), without any network.
#ifndef NATIVE_STUB_ASYNCUDP_H
#define NATIVE_STUB_ASYNCUDP_H

#include "Arduino.h"
#include <vector>

class IPAddress {
public:
    uint8_t b[4] = {0, 0, 0, 0};
    IPAddress() {}
    IPAddress(uint8_t a, uint8_t c, uint8_t d, uint8_t e) { b[0] = a; b[1] = c; b[2] = d; b[3] = e; }
    bool fromString(const char*) { b[0] = 192; b[1] = 168; b[2] = 4; b[3] = 2; return true; }
    uint8_t operator[](int i) const { return b[i]; }
    bool operator==(const IPAddress& o) const { return memcmp(b, o.b, 4) == 0; }
    String toString() const { return String("192.168.4.2"); }
};

// Datagrams "sent" by any AsyncUDP instance, in order
inline std::vector<std::vector<uint8_t>> g_udpDatagrams;

class AsyncUDP {
public:
    size_t writeTo(const uint8_t* data, size_t len, const IPAddress&, uint16_t) {
        g_udpDatagrams.emplace_back(data, data + len);
        return len;
    }
};

#endif // NATIVE_STUB_ASYNCUDP_H
