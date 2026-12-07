#include <astia/common.hpp>

#include <coroutine>

/*
 * Tests that include the filesystem headers instantiate task destructors even
 * when they never run a coroutine.  The real resume queue provides
 * cancel_resume; tests that exercise tasks link it.  This weak fallback keeps
 * the vtable/task objects linkable for the rest and is overridden by the
 * strong definition wherever the runtime is present.
 */

namespace astia::core {
    __attribute__((weak)) void cancel_resume(std::coroutine_handle<> continuation,
                                             u64                     generation) {
        (void) generation;

        if (continuation && !continuation.done())
            continuation.resume();
    }
} // namespace astia::core
