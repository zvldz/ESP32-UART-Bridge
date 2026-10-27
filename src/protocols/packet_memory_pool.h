#ifndef PACKET_MEMORY_POOL_H
#define PACKET_MEMORY_POOL_H

#include "protocol_types.h"
#include "../logging.h"
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <new>

// Simple slab allocator for packet buffers
template<size_t BlockSize, size_t BlockCount>
class MemoryPool {
private:
    struct Block {
        uint8_t data[BlockSize];
        bool inUse;
    };
    
    Block blocks[BlockCount];
    SemaphoreHandle_t mutex;
    uint32_t allocCount;
    uint32_t freeCount;
    uint32_t failCount;
    
public:
    MemoryPool() : allocCount(0), freeCount(0), failCount(0) {
        mutex = xSemaphoreCreateMutex();
        for (size_t i = 0; i < BlockCount; i++) {
            blocks[i].inUse = false;
        }
    }
    
    uint8_t* allocate() {
        xSemaphoreTake(mutex, portMAX_DELAY);
        
        for (size_t i = 0; i < BlockCount; i++) {
            if (!blocks[i].inUse) {
                blocks[i].inUse = true;
                allocCount++;
                xSemaphoreGive(mutex);
                return blocks[i].data;
            }
        }
        
        failCount++;
        xSemaphoreGive(mutex);
        return nullptr;  // Pool exhausted
    }
    
    // Returns true if ptr belonged to this pool and was released.
    // false = pointer is not from this pool (e.g. a heap-fallback block whose
    // size happens to match the pool block size) — caller must free it itself.
    bool deallocate(uint8_t* ptr) {
        if (!ptr) return true;  // Nothing to do, but not the caller's problem either

        xSemaphoreTake(mutex, portMAX_DELAY);

        for (size_t i = 0; i < BlockCount; i++) {
            if (blocks[i].data == ptr) {
                if (!blocks[i].inUse) {
                    // Double free: report it and leave the pool state untouched
                    // (counters stay consistent). The pointer is still pool-owned,
                    // so the caller must not delete[] it.
                    log_msg(LOG_ERROR, "Pool: double free of block %zu!", i);
                    xSemaphoreGive(mutex);
                    return true;
                }
                blocks[i].inUse = false;
                freeCount++;
                xSemaphoreGive(mutex);
                return true;
            }
        }

        xSemaphoreGive(mutex);
        return false;
    }
    
    size_t getBlockSize() const { return BlockSize; }
    uint32_t getAllocCount() const { return allocCount; }
    uint32_t getFreeCount() const { return freeCount; }
    uint32_t getFailCount() const { return failCount; }
};

// Global packet memory pool manager
class PacketMemoryPool {
private:
    // Pools for different packet sizes
    MemoryPool<64, 30> smallPool;     // Control packets (30 blocks)
    MemoryPool<128, 60> mediumPool;   // Increased for MAVFtp bulk transfers
    MemoryPool<288, 20> mavlinkPool;  // MAVLink v2 max (20 blocks)
    MemoryPool<512, 10> rawPool;      // RAW chunks (10 blocks)
    
    // Rate limiting for "Pool exhausted" messages
    uint32_t lastExhaustedLog = 0;
    
    // Private constructor for singleton
    PacketMemoryPool() = default;
    
public:
    static PacketMemoryPool* getInstance() {
        static PacketMemoryPool instance;  // Thread-safe in C++11+
        return &instance;
    }
    
    uint8_t* allocate(size_t size, size_t& allocatedSize) {
        uint8_t* ptr = nullptr;
        
        if (size <= 64) {
            ptr = smallPool.allocate();
            allocatedSize = 64;
        } else if (size <= 128) {
            ptr = mediumPool.allocate();
            allocatedSize = 128;            
        } else if (size <= 288) {
            ptr = mavlinkPool.allocate();
            allocatedSize = 288;
        } else if (size <= 512) {
            ptr = rawPool.allocate();
            allocatedSize = 512;
        } else {
            // Too big for pools - fall back to heap (with warning)
            log_msg(LOG_WARNING, "Pool: Size %zu too big, using heap", size);
            ptr = new (std::nothrow) uint8_t[size];
            allocatedSize = ptr ? size : 0;
            return ptr;
        }
        
        if (!ptr) {
            // Pool exhausted - fall back to heap with rate limiting
            uint32_t now = millis();
            if (now - lastExhaustedLog > 1000) {  // Log no more than once per second
                log_msg(LOG_INFO, "Pool exhausted for size %zu, using heap", size);  // INFO instead of WARNING
                lastExhaustedLog = now;
            }
            // nothrow: exceptions are disabled project-wide; on OOM return nullptr
            // so callers' !ptr guards work instead of an abort inside new
            ptr = new (std::nothrow) uint8_t[size];
            allocatedSize = ptr ? size : 0;
        }
        
        return ptr;
    }
    
    void deallocate(uint8_t* ptr, size_t allocatedSize) {
        if (!ptr) return;

        // Route by size first; a heap-fallback block (allocated when the pool was
        // exhausted) can carry a pool-matching size — the pool rejects it by
        // pointer identity and we free it to the heap instead of leaking it
        bool released;
        if (allocatedSize == 64) {
            released = smallPool.deallocate(ptr);
        } else if (allocatedSize == 128) {
            released = mediumPool.deallocate(ptr);
        } else if (allocatedSize == 288) {
            released = mavlinkPool.deallocate(ptr);
        } else if (allocatedSize == 512) {
            released = rawPool.deallocate(ptr);
        } else {
            released = false;  // Was allocated from heap
        }

        if (!released) {
            delete[] ptr;
        }
    }
    
    void getStats(char* buffer, size_t bufSize) {
        snprintf(buffer, bufSize,
                "Pool Stats:"
                " Small(64B): alloc=%u free=%u fail=%u,"
                " Medium(128B): alloc=%u free=%u fail=%u,"
                " MAVLink(288B): alloc=%u free=%u fail=%u,"
                " RAW(512B): alloc=%u free=%u fail=%u",
                smallPool.getAllocCount(), smallPool.getFreeCount(), smallPool.getFailCount(),
                mediumPool.getAllocCount(), mediumPool.getFreeCount(), mediumPool.getFailCount(),
                mavlinkPool.getAllocCount(), mavlinkPool.getFreeCount(), mavlinkPool.getFailCount(),
                rawPool.getAllocCount(), rawPool.getFreeCount(), rawPool.getFailCount());
    }
};

// Implementation of ParsedPacket methods
inline ParsedPacket ParsedPacket::duplicate() const {
    ParsedPacket copy = *this;
    
    // Allocate from pool
    copy.pool = PacketMemoryPool::getInstance();
    copy.data = copy.pool->allocate(size, copy.allocSize);
    
    if (copy.data) {
        memcpy(copy.data, data, size);
    } else {
        // Allocation failed
        copy.size = 0;
        copy.allocSize = 0;
    }
    
    return copy;
}

inline void ParsedPacket::free() {
    if (data) {
        if (pool) {
            pool->deallocate(data, allocSize);
        } else if (allocSize > 0) {
            // Was allocated directly
            delete[] data;
        }
        // allocSize == 0 (with pool == nullptr) is a sentinel meaning
        // "the buffer is owned by someone else, don't free it here"
        // (e.g. TerminalParser reuses a class-member buffer for zero-alloc hot path)
        data = nullptr;
        size = 0;
        allocSize = 0;
    }
}

#endif // PACKET_MEMORY_POOL_H