// Non-throwing operator new that really returns nullptr on out-of-memory.
//
// C++ exceptions are disabled in the build (CONFIG_COMPILER_CXX_EXCEPTIONS off).
// The toolchain's nothrow new calls the throwing new and catches the exception,
// but with exceptions disabled the throw itself (__cxa_allocate_exception stub)
// calls abort() - the device reboots instead of getting nullptr. Callers that
// check for nullptr (ESPAsyncWebServer response buffers, packet memory pool)
// rely on the nothrow contract, so replace these operators with plain malloc.
// Memory from malloc is released by the default operator delete (free).

#include <cstdlib>
#include <new>

void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    return std::malloc(size ? size : 1);
}

void* operator new[](std::size_t size, const std::nothrow_t&) noexcept {
    return std::malloc(size ? size : 1);
}
