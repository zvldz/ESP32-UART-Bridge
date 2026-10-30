// AsyncUDP stub: native tests never send datagrams; the sender only needs
// the types and a writeTo() that reports success.
#ifndef NATIVE_STUB_ASYNCUDP_H
#define NATIVE_STUB_ASYNCUDP_H

#include "Arduino.h"

class IPAddress {
public:
    uint8_t b[4] = {0, 0, 0, 0};
    IPAddress() {}
    IPAddress(uint8_t a, uint8_t c, uint8_t d, uint8_t e) { b[0] = a; b[1] = c; b[2] = d; b[3] = e; }
    bool fromString(const char*) { return true; }
    uint8_t operator[](int i) const { return b[i]; }
    bool operator==(const IPAddress& o) const { return memcmp(b, o.b, 4) == 0; }
    String toString() const { return String("0.0.0.0"); }
};

class AsyncUDP {
public:
    size_t writeTo(const uint8_t*, size_t len, const IPAddress&, uint16_t) { return len; }
};

#endif // NATIVE_STUB_ASYNCUDP_H
