// Minimal Arduino Preferences (NVS) stub for native host tests.
// Storage is process-wide, so it survives "reboots" simulated by a test.
#ifndef NATIVE_STUB_PREFERENCES_H
#define NATIVE_STUB_PREFERENCES_H

#include <cstdint>
#include <map>
#include <string>

inline std::map<std::string, long long>& test_nvs_storage() {
    static std::map<std::string, long long> storage;
    return storage;
}

class Preferences {
public:
    bool begin(const char* ns, bool readOnly = false) { (void)readOnly; ns_ = ns; return true; }
    void end() {}
    unsigned long getULong(const char* key, unsigned long def = 0) { return (unsigned long)get(key, def); }
    int getInt(const char* key, int def = 0) { return (int)get(key, def); }
    size_t putULong(const char* key, unsigned long v) { test_nvs_storage()[k(key)] = v; return sizeof(v); }
    size_t putInt(const char* key, int v) { test_nvs_storage()[k(key)] = v; return sizeof(v); }
    uint8_t getUChar(const char* key, uint8_t def = 0) { return (uint8_t)get(key, def); }
    size_t putUChar(const char* key, uint8_t v) { test_nvs_storage()[k(key)] = v; return sizeof(v); }

private:
    std::string ns_;
    std::string k(const char* key) const { return ns_ + "/" + key; }
    long long get(const char* key, long long def) const {
        auto it = test_nvs_storage().find(k(key));
        return it == test_nvs_storage().end() ? def : it->second;
    }
};

#endif
