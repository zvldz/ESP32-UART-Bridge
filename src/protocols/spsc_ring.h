#ifndef SPSC_RING_H
#define SPSC_RING_H

#include <atomic>
#include <cstdint>
#include <cstddef>
#include <cstring>

// Lock-free single-producer / single-consumer ring buffer.
//
// Usage:
//   - ONE producer thread calls write()
//   - ONE consumer thread calls getSegments() + commit()
//
// Memory ordering: the producer publishes data with a release-store on the
// head index; the consumer reads it with an acquire-load. The producer reads
// the tail (space freed by consumer) with acquire; the consumer releases the
// tail after committing. This guarantees the consumer never sees a partial
// write and the producer never reuses space still being read.
//
// write() is whole-or-nothing: if the buffer lacks space for the entire write
// it returns false and writes nothing, so message/sentence boundaries are
// always preserved.
class SpscRing {
public:
    SpscRing() : buf(nullptr), capacity(0), mask(0) {}
    ~SpscRing() { delete[] buf; }

    // Initialise with a power-of-2 capacity >= size bytes.
    void init(size_t size) {
        delete[] buf;
        capacity = 1;
        while (capacity < size) capacity <<= 1;
        mask = capacity - 1;
        buf = new uint8_t[capacity];
        head.store(0, std::memory_order_relaxed);
        tail.store(0, std::memory_order_relaxed);
    }

    size_t capacity_bytes() const { return capacity; }

    // Producer: write len bytes. Returns true only if the whole write fit.
    bool write(const uint8_t* data, size_t len) {
        if (len == 0 || len >= capacity) return false;
        const size_t h = head.load(std::memory_order_relaxed);
        const size_t t = tail.load(std::memory_order_acquire);
        const size_t free = (t + capacity - h - 1) & mask;  // leave 1 empty
        if (len > free) return false;

        const size_t toEnd = capacity - h;
        if (len <= toEnd) {
            memcpy(buf + h, data, len);
        } else {
            memcpy(buf + h, data, toEnd);
            memcpy(buf, data + toEnd, len - toEnd);
        }
        head.store((h + len) & mask, std::memory_order_release);
        return true;
    }

    // Consumer: bytes currently available to read.
    size_t available() const {
        const size_t h = head.load(std::memory_order_acquire);
        const size_t t = tail.load(std::memory_order_relaxed);
        return (h + capacity - t) & mask;
    }

    struct Segment {
        const uint8_t* data;
        size_t size;
    };

    // Consumer: get up to two segments covering the available data (zero-copy,
    // does not advance the read pointer). Segments cover contiguous memory;
    // s2 is empty unless the data wraps around the buffer end.
    void getSegments(Segment& s1, Segment& s2) {
        const size_t h = head.load(std::memory_order_acquire);
        const size_t t = tail.load(std::memory_order_relaxed);
        const size_t avail = (h + capacity - t) & mask;
        if (avail == 0) {
            s1 = {nullptr, 0};
            s2 = {nullptr, 0};
            return;
        }
        const size_t toEnd = capacity - t;
        if (avail <= toEnd) {
            s1 = {buf + t, avail};
            s2 = {nullptr, 0};
        } else {
            s1 = {buf + t, toEnd};
            s2 = {buf, avail - toEnd};
        }
    }

    // Consumer: advance the read pointer by len after reading the segments.
    void commit(size_t len) {
        const size_t t = tail.load(std::memory_order_relaxed);
        tail.store((t + len) & mask, std::memory_order_release);
    }

private:
    uint8_t* buf;
    size_t capacity;
    size_t mask;
    std::atomic<size_t> head{0};  // write index (producer)
    std::atomic<size_t> tail{0};  // read index (consumer)
};

#endif // SPSC_RING_H
