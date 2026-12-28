#include <astia/di/context.hpp>
#include <astia/di/failure.hpp>

// Weak defaults for host test binaries, overridden by the kernel definition
// when a test links src/init/init.cpp directly.
namespace astia::di {
    __attribute__((weak)) context*        active_context = nullptr;
    __attribute__((weak)) failure_handler on_failure     = nullptr;
} // namespace astia::di
