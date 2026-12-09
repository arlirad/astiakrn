#pragma once

#include <astia/common.hpp>

namespace astia::proc {
    /// Spawns a detached kernel thread running `entry(argument)`.  Code the
    /// thread can execute must stay mapped for as long as it can run: a module
    /// that starts one must stay resident.
    bool spawn_thread(void (*entry)(void*), void* argument);

    /// Yields the current kernel thread to the scheduler.
    void yield();
} // namespace astia::proc
