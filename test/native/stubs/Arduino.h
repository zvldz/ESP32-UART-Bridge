// Minimal Arduino core stub for native host tests.
// Provides a controllable fake clock so tests can drive timing logic.
#ifndef NATIVE_STUB_ARDUINO_H
#define NATIVE_STUB_ARDUINO_H

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <cstdlib>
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
    long toInt() const { return strtol(c_str(), nullptr, 10); }
    String substring(size_t from, size_t to) const { return from < size() ? String(substr(from, to - from)) : String(); }
    // Writer interface, so ArduinoJson can serialize into a String
    size_t write(uint8_t c) { push_back((char)c); return 1; }
    size_t write(const uint8_t* buf, size_t n) { append((const char*)buf, n); return n; }
private:
    static std::string fmt(double v, int decimals) {
        char b[48];
        snprintf(b, sizeof(b), "%.*f", decimals, v);
        return b;
    }
};

// RTC slow memory attribute: plain globals on the host
#ifndef RTC_NOINIT_ATTR
#define RTC_NOINIT_ATTR
#endif

// ESP object: scriptable free heap
inline uint32_t& test_free_heap() { static uint32_t heap = 200000; return heap; }
class EspClass {
public:
    uint32_t getFreeHeap() { return test_free_heap(); }
};
inline EspClass ESP;

#endif // NATIVE_STUB_ARDUINO_H
