// In-memory LittleFS stub for native host tests: a path -> content map that
// survives "reboots" within one test process (test_fs_files() to inspect/reset).
#ifndef NATIVE_STUB_LITTLEFS_H
#define NATIVE_STUB_LITTLEFS_H

#include <map>
#include <string>
#include <cstring>
#include <cstdint>
#include "Arduino.h"

inline std::map<std::string, std::string>& test_fs_files() {
    static std::map<std::string, std::string> files;
    return files;
}

// Bytes a write can still store (-1 = unlimited): simulates a full flash
inline long& test_fs_write_budget() { static long budget = -1; return budget; }

class File {
public:
    File() = default;
    File(const std::string& path, bool writing) : path_(path), writing_(writing), valid_(true) {
        if (!writing_) data_ = test_fs_files()[path_];
    }
    explicit operator bool() const { return valid_; }
    size_t size() const { return writing_ ? data_.size() : test_fs_files()[path_].size(); }
    int read() { return pos_ < data_.size() ? (unsigned char)data_[pos_++] : -1; }
    size_t readBytes(char* buf, size_t n) {
        size_t k = std::min(n, data_.size() - pos_);
        memcpy(buf, data_.data() + pos_, k);
        pos_ += k;
        return k;
    }
    size_t write(uint8_t c) { return write(&c, 1); }
    size_t write(const uint8_t* buf, size_t n) {
        long& budget = test_fs_write_budget();
        if (budget >= 0 && (long)n > budget) n = (size_t)budget;
        if (budget >= 0) budget -= (long)n;
        data_.append((const char*)buf, n);
        return n;
    }
    size_t print(const std::string& s) { return write((const uint8_t*)s.data(), s.size()); }
    String readString() { String s(data_.substr(pos_)); pos_ = data_.size(); return s; }
    void close() {
        if (valid_ && writing_) test_fs_files()[path_] = data_;
        valid_ = false;
    }
private:
    std::string path_;
    std::string data_;
    size_t pos_ = 0;
    bool writing_ = false;
    bool valid_ = false;
};

class LittleFSClass {
public:
    bool exists(const char* path) { return test_fs_files().count(path) > 0; }
    File open(const char* path, const char* mode) {
        bool w = mode && mode[0] == 'w';
        if (!w && !exists(path)) return File();
        return File(path, w);
    }
    bool remove(const char* path) { return test_fs_files().erase(path) > 0; }
    bool rename(const char* from, const char* to) {
        auto& files = test_fs_files();
        auto it = files.find(from);
        if (it == files.end()) return false;
        files[to] = it->second;
        files.erase(from);
        return true;
    }
};

inline LittleFSClass LittleFS;

#endif
