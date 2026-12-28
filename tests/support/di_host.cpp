#include <astia/di/context.hpp>
#include <astia/di/failure.hpp>

#include "di_context.hpp"

// Weak defaults for host test binaries, overridden by the kernel definition
// when a test links src/init/init.cpp directly.
namespace astia::di {
    __attribute__((weak)) context*        active_context = nullptr;
    __attribute__((weak)) failure_handler on_failure     = nullptr;
} // namespace astia::di

namespace {
    __attribute__((constructor(101))) void install_host_di_context() {
        astia_test::install_di_context();
    }
} // namespace
