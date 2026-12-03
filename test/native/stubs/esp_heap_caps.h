// heap_caps stub: capabilities are irrelevant on the host, plain malloc/free.
#ifndef NATIVE_STUB_HEAP_CAPS_H
#define NATIVE_STUB_HEAP_CAPS_H

#include <cstdlib>
#include <cstddef>

#define MALLOC_CAP_DMA      (1 << 3)
#define MALLOC_CAP_INTERNAL (1 << 11)
#define MALLOC_CAP_SPIRAM   (1 << 10)
#define MALLOC_CAP_8BIT     (1 << 2)
#define MALLOC_CAP_DEFAULT  0

// esp_system bits that buffer code reaches for in fatal paths
#include <cstdlib>
inline void esp_restart() { abort(); }

inline void* heap_caps_malloc(size_t size, unsigned caps) { (void)caps; return malloc(size); }
inline void heap_caps_free(void* ptr) { free(ptr); }
inline size_t heap_caps_get_free_size(unsigned caps) { (void)caps; return 1024 * 1024; }
inline size_t heap_caps_get_largest_free_block(unsigned caps) { (void)caps; return 1024 * 1024; }

#endif // NATIVE_STUB_HEAP_CAPS_H
