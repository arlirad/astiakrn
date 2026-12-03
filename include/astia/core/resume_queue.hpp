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

    /// Scheduler-owned continuation handoff. Producers may publish a
    /// coroutine from IRQ/task context; only the owning CPU drains it.
    ///
    /// Invariant: a parked resume entry is never lost when its CPU goes
    /// offline and is resumed exactly once. `resume_queue_offline()` moves
    /// every parked entry to a live CPU in FIFO order and redirects later
    /// publishers there; a publisher that finds no accepting queue returns
    /// false, so the caller's inline fallback resumes it exactly once.
    bool schedule_resume(std::coroutine_handle<> continuation, u64 generation = 0);
    void cancel_resume(std::coroutine_handle<> continuation, u64 generation = 0);
    u32  drain_resumes(u32 budget = 256);

    /// Scheduler lifecycle hook, called while `cpu_index` is parked and
    /// before it is marked offline. Moves its parked entries to the accepting
    /// queue reachable from `target_index` and closes the source queue, so a
    /// later publisher is redirected instead of stranding its entry. Returns
    /// false when the entries cannot all be moved; the CPU must then stay
    /// online and keep draining them.
    bool resume_queue_offline(u32 cpu_index, u32 target_index);

    /// Scheduler lifecycle hook, called when `cpu_index` comes back online:
    /// accept and drain its own queue again.
    void resume_queue_online(u32 cpu_index);

#ifdef ASTIA_HOST_TEST
    namespace detail {
        void reset_resume_queues_for_test();
    } // namespace detail
#endif
} // namespace astia::core
