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

    /// Wake private futex waiters of `owner` on `address` from kernel context.
    ///
    /// The AIO completion path may run in another process's context (a
    /// detached operation resumed by a foreign ready-queue poll), so the
    /// owning address space cannot be recovered from the current process.
    /// The caller names the owner explicitly; waiters are matched by
    /// (owner, address), exactly like the private FUTEX_WAKE path.  No user
    /// memory is dereferenced.
    i64 futex_wake_for(process* owner, u64 address, u32 count);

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

#if defined(ASTIA_FUTEX_HOST_TEST)
    namespace detail {
        struct futex_test_registration {
            u64 ticket  = 0;
            u32 slot    = ~u32{0};
            u64 address = 0;
        };

        core::task<i64> futex_test_wait(thread* self, u32* word, u32 expected,
                                        u64 address, u64 deadline,
                                        bool cancellation_point = false);
        bool futex_test_park(futex_test_registration& registration, thread* self,
                             i64* result, u64 address, u32 expected, u64 deadline,
                             bool cancellation_point = false);
        bool futex_test_complete(const futex_test_registration& registration,
                                 thread*                        self);
        /// Test seam: runs inside the park, under the bucket lock and just
        /// before the continuation is armed.  It lets a test inject the wake
        /// that races the arm.
        using futex_test_pre_arm = void (*)(thread&);
        extern futex_test_pre_arm futex_test_pre_arm_hook;
        void                      futex_test_set_pre_arm(futex_test_pre_arm hook);
        bool                      futex_test_detach(thread* target);
        u32                       futex_test_wake(u64 address, u32 count);
        void                      futex_test_expire(u64 now);
        void                      futex_test_reset();
        u32                       futex_test_waiter_count();
    } // namespace detail
#endif
} // namespace astia::proc
