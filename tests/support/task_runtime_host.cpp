#include <astia/common.hpp>

#include <coroutine>

/*
 * Tests that include the filesystem or I/O headers reference the runtime
 * hooks even when they never drive an async operation.  The real resume queue
 * and kernel runtime provide the strong definitions; these weak fallbacks keep
 * the objects linkable for tests that do not include those runtimes and are
 * overridden wherever the strong definitions are present.
 */

namespace astia::core {
    __attribute__((weak)) void cancel_resume(std::coroutine_handle<> continuation,
                                             u64                     generation) {
        (void) generation;

        if (continuation && !continuation.done())
            continuation.resume();
    }
} // namespace astia::core

namespace astia::proc {
    class thread;

    __attribute__((weak)) thread* current_thread() {
        return nullptr;
    }
} // namespace astia::proc

namespace astia::sys {
    __attribute__((weak)) void io_service_ready_direct(const void*) {}
} // namespace astia::sys

namespace {
    thread_local void* host_task_context = nullptr;
}

extern "C" void* astia_task_context_get() {
    return host_task_context;
}

extern "C" void* astia_task_context_set(void* value) {
    void* old = host_task_context;

    host_task_context = value;

    return old;
}

namespace astia::core::detail {
    struct task_link;

    __attribute__((weak)) task_link* task_submit_root() {
        return nullptr;
    }

    __attribute__((weak)) task_link* task_pump_root() {
        return nullptr;
    }

    __attribute__((weak)) task_link* task_begin_resume(task_link*) {
        return nullptr;
    }

    __attribute__((weak)) void task_end_resume(task_link*, task_link*) {}
} // namespace astia::core::detail
