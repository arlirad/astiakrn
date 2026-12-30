#pragma once

#include <astia/core/mpmc_queue.hpp>

#include <coroutine>

namespace astia::core {
    enum class init_error : u8 {
        none,
        allocation_failed,
    };

    const char* init_error_text(init_error error);

    init_error initialize_resume_queues();

    /// Allocate a process-wide unique generation for a resume handoff.
    /// Fresh generations keep a recycled coroutine frame from matching a
    /// still-running queue slot left by its previous occupant.
#if defined(ASTIA_HOST_TEST) || defined(ASTIA_MODULE_HOST_TEST)
    u64 next_resume_generation() __attribute__((weak));
#else
    u64 next_resume_generation();
#endif

    /// Scheduler-owned continuation handoff. Producers may publish a
    /// coroutine from IRQ/task context; only the owning CPU drains it.
    bool schedule_resume(std::coroutine_handle<> continuation, u64 generation = 0);
    void cancel_resume(std::coroutine_handle<> continuation, u64 generation = 0);
    u32  drain_resumes(u32 budget = 256);

#ifdef ASTIA_HOST_TEST
    namespace detail {
        void reset_resume_queues_for_test();
    } // namespace detail
#endif
} // namespace astia::core
