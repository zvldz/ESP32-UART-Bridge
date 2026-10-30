// Minimal Arduino core stub for native host tests.
// Provides a controllable fake clock so tests can drive timing logic.
#ifndef NATIVE_STUB_ARDUINO_H
#define NATIVE_STUB_ARDUINO_H

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <string>
#include <algorithm>

using std::min;
using std::max;

// Fake clock (implemented in stubs/stubs.cpp)
uint32_t millis();
uint32_t micros();
void test_set_millis(uint32_t ms);
void test_advance_millis(uint32_t ms);
void test_advance_micros(uint32_t us);

inline void delay(uint32_t ms) { test_advance_millis(ms); }
inline void yield() {}

// Minimal Print base (only declarations reference it, e.g. config_to_json_stream)
class Print {
public:
    virtual ~Print() {}
    virtual size_t write(uint8_t c) = 0;
    virtual size_t write(const uint8_t* buf, size_t n) {
        size_t i = 0;
        while (i < n && write(buf[i])) i++;
        return i;
    }
};

// Minimal Arduino String on top of std::string (enough for log/diag signatures)
class String : public std::string {
public:
    String() : std::string() {}
    String(const char* s) : std::string(s ? s : "") {}
    String(const std::string& s) : std::string(s) {}
    String(int v) : std::string(std::to_string(v)) {}
    String(unsigned v) : std::string(std::to_string(v)) {}
    String(float v, int decimals) : std::string(fmt(v, decimals)) {}
    String(double v, int decimals) : std::string(fmt(v, decimals)) {}
    unsigned int length() const { return (unsigned int)std::string::length(); }
    bool isEmpty() const { return empty(); }
private:
    static std::string fmt(double v, int decimals) {
        char b[48];
        snprintf(b, sizeof(b), "%.*f", decimals, v);
        return b;
    }
};

#endif // NATIVE_STUB_ARDUINO_H
