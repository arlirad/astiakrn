#pragma once

#include <astia/arch/platform.hpp>
#include <astia/resource_limits.hpp>

#include "process.hpp"

namespace astia::proc::scheduler {
    inline constexpr u32 max_cpu_count      = arch::platform::max_cpu_count;
    inline constexpr u32 run_queue_capacity = resource_limits::queue::scheduler_runnable;
    inline constexpr u32 run_queue_rebalance_slack = 1;
    inline constexpr u32 nice_charge_scale         = 1024;

    /// Longest vruntime credit a woken thread may carry into the run queue.
    /// A thread that slept through a long run is placed at most this far
    /// behind the queue epoch; without the bound a stale sleeper can
    /// monopolise the CPU for the whole lag it accumulated.  The value is a
    /// policy guess - it buys an interactive wake a few ticks of head start
    /// while keeping the starvation window bounded - and needs VM statistics
    /// to tune (astiakrn#1154).
    inline constexpr u64 wake_lag_bound = 4ull * nice_charge_scale;

    /// Longest vruntime head start a freshly forked thread may carry into its
    /// first turn.  The child still runs before its parent, as it always has,
    /// but a CPU-bound child cannot monopolise the CPU for more than about
    /// this many ticks before the rest of the system is scheduled again.
    inline constexpr u32 fork_admission_lead_ticks = 100;

    enum class thread_options : u8 {
        pinned     = 0,
        migratable = 1u << 0,
    };

    /// Initialize the scheduler state for one logical CPU. Threads are pinned
    /// to this CPU until migration and TLB shootdown are implemented.
    bool init();
    bool init_cpu(u32 cpu_index);
    bool start_cpu(u32 cpu_index);
    /// Take an online CPU out of service, migrating every queued and deferred
    /// runnable thread to the calling CPU.  The caller must have parked the
    /// CPU first: a CPU whose current thread is not its idle thread is
    /// refused.  The idle thread is retained for a later `init_cpu`.
    bool offline_cpu(u32 cpu_index);
    mm::shptr<thread>
    create_kernel(kernel_entry entry, void* argument,
                  scheduling_class sched_class = scheduling_class::normal, i32 nice = 0,
                  u8 rt_priority = 0, thread_options options = thread_options::pinned);
    mm::shptr<thread>
         create_kernel_on(u32 cpu_index, kernel_entry entry, void* argument,
                          scheduling_class sched_class = scheduling_class::normal,
                          i32 nice = 0, u8 rt_priority = 0,
                          thread_options options = thread_options::pinned);
    bool spawn_kernel(kernel_entry entry, void* argument,
                      scheduling_class sched_class = scheduling_class::normal,
                      i32 nice = 0, u8 rt_priority = 0,
                      thread_options options = thread_options::pinned);
    /// Move a queued runnable thread to another initialized CPU.
    bool migrate(thread* value, u32 cpu_index);
    bool wake(thread* value);
    void tick(bool from_user);
    bool runnable_ready();
    void yield();
    bool ready();
} // namespace astia::proc::scheduler
