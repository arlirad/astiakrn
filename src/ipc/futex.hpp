#pragma once

#include <astia/common.hpp>
#include <astia/core/task.hpp>
#include <astia/signal.hpp>

namespace astia::ipc {
    using futex_operation_mask                                 = u32;
    inline constexpr futex_operation_mask futex_private_bit    = 1u << 7;
    inline constexpr futex_operation_mask futex_cancelable_bit = 1u << 8;

    enum class futex_operation : u32 {
        wait = 0,
        wake = 1,
    };
} // namespace astia::ipc

namespace astia::proc {
    class process;
    class thread;

    core::task<i64> futex_wait(u64 address, u32 expected, u64 timeout,
                               bool cancellation_point, bool shared);
    i64             futex_wake(u64 address, u32 count, bool shared);

    bool futex_interrupt_process(process* owner, signal_number signal);

    /// Completes any futex wait belonging to `target` with -EINTR.  Used by
    /// the signal path: a futex wait is interruptible by signals whether or
    /// not it is a cancellation point.
    bool futex_interrupt_thread(thread* target);

    /// Outcome of a cancellation request against a thread's futex wait.
    enum class futex_cancel_result : u8 {
        /// The thread holds no futex waiter.
        not_waiting,
        /// A waiter that opted in to cancellation was completed with -EINTR.
        interrupted,
        /// The thread waits on a futex that is not a cancellation point.  The
        /// waiter stays registered and cancellation is delivered at the
        /// thread's next cancellation point.
        deferred,
    };

    /// Delivers a cancellation request to a futex wait.  Waits submitted with
    /// `cancellation_point = false` stay parked; the requester must not wake
    /// them, so the cancellation remains pending until the thread reaches a
    /// real cancellation point.
    futex_cancel_result futex_cancel_thread(thread* target);

    /// Remove all futex waiters owned by a process before its thread table is
    /// destroyed.  Waiter slots retain their thread ownership independently,
    /// so a wake detached on another CPU cannot use a freed raw pointer.
    void futex_remove_process(process* owner);
    void futex_tick();
} // namespace astia::proc
