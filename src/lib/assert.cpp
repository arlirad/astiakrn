#include <astia/common.hpp>

#include "../core/panic.hpp"

// Vendored freestanding C compiled into the kernel (zstd, miniz) still
// carries assert(3).  The kernel links no C library, so provide the backend:
// report the assertion and stop the kernel.  Host test builds keep the host
// libc's implementation.
#if !defined(ASTIA_HOST_TEST)
extern "C" [[noreturn]] void __assert_fail(const char* assertion, const char* file,
                                           unsigned int line, const char* function) {
    astia::core::kpanic("assert: %s at %s:%u (%s)", assertion, file, line, function);
}
#endif
