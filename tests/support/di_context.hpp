#pragma once

#include <astia/di/context.hpp>

#include <new>

namespace astia_test {
    /// Install a process-lifetime DI context for host test binaries.
    ///
    /// Some tests keep block devices in static storage whose destructors run
    /// after main() returns and still resolve DI services. A stack context
    /// would end before those destructors, so keep one alive for the process.
    inline astia::di::context& process_di_context() {
        alignas(
            astia::di::context) static unsigned char storage[sizeof(astia::di::context)];
        static astia::di::context*                   context = nullptr;

        if (context == nullptr)
            context = new (storage) astia::di::context{};

        return *context;
    }

    inline void install_di_context() {
        astia::di::install(process_di_context());
    }
} // namespace astia_test
