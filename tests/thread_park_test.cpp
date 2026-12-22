// Pins the wait_park contract against the lost-wakeup race: a thread may only
// park when no continuation is already queued in _pending_resume.  The test
// drives the shipping thread.cpp implementation directly, so the scheduler,
// timers, and QEMU are not involved.

#include <astia/arch/context.hpp>
#include <astia/mm/heap.hpp>

#include "support/test.hpp"
#include "thread.hpp"
#include "wake_policy.hpp"

#include <coroutine>
#include <cstdlib>

namespace astia::arch {
    struct context {};

    context* context_create() {
        return nullptr;
    }

    void context_destroy(context*) {}
} // namespace astia::arch

namespace astia::mm::heap {
    void free(void*) {}
} // namespace astia::mm::heap

namespace {
    struct probe {
        struct promise_type {
            probe get_return_object() {
                return probe{std::coroutine_handle<promise_type>::from_promise(*this)};
            }

            std::suspend_always initial_suspend() noexcept {
                return {};
            }

            std::suspend_always final_suspend() noexcept {
                return {};
            }

            void return_void() {}

            void unhandled_exception() {
                std::abort();
            }
        };

        std::coroutine_handle<promise_type> handle;

        ~probe() {
            if (handle)
                handle.destroy();
        }
    };

    probe resume_probe(bool& resumed) {
        resumed = true;

        co_return;
    }
} // namespace

ASTIA_TEST(thread_park_without_pending_resume_blocks) {
    astia::proc::thread value(nullptr, 1);

    ASTIA_CHECK(value.park_unless_woken());
    ASTIA_CHECK(value.state() == astia::proc::thread_state::blocked);
}

ASTIA_TEST(thread_park_with_pending_resume_keeps_it_for_the_caller) {
    astia::proc::thread value(nullptr, 2);

    bool resumed = false;

    probe pending = resume_probe(resumed);

    value.request_resume(pending.handle);
    ASTIA_CHECK(!value.park_unless_woken());
    ASTIA_CHECK(value.state() != astia::proc::thread_state::blocked);
    ASTIA_CHECK(!resumed);

    value.resume_pending();
    ASTIA_CHECK(resumed);
}

// The signal park must observe a continuation that is already queued, like
// the generic park: parking anyway would strand the resume behind a wait
// whose only drain point is the wait_park loop the signal path bypasses.
ASTIA_TEST(thread_signal_park_with_pending_resume_keeps_it_for_the_caller) {
    astia::proc::thread value(nullptr, 12);

    bool resumed = false;

    probe pending = resume_probe(resumed);

    value.request_resume(pending.handle);
    ASTIA_CHECK(!value.arm_park_unless_cancelled(pending.handle));
    ASTIA_CHECK(value.state() != astia::proc::thread_state::blocked);
    ASTIA_CHECK(!resumed);

    value.resume_pending();
    ASTIA_CHECK(resumed);
}

// The futex/signal arm must observe a continuation that is already queued,
// like the generic park: parking anyway would strand the resume behind a
// wait whose only drain point is the wait_park loop it bypasses.
ASTIA_TEST(thread_arm_wait_with_pending_resume_keeps_it_for_the_caller) {
    astia::proc::thread value(nullptr, 13);

    bool resumed = false;

    probe pending = resume_probe(resumed);

    value.request_resume(pending.handle);
    ASTIA_CHECK(!value.arm_wait(pending.handle, true));
    ASTIA_CHECK(value.state() != astia::proc::thread_state::blocked);
    ASTIA_CHECK(!resumed);

    value.resume_pending();
    ASTIA_CHECK(resumed);
}

ASTIA_TEST(thread_park_after_draining_a_resume_blocks) {
    astia::proc::thread value(nullptr, 3);

    bool resumed = false;

    probe pending = resume_probe(resumed);

    value.request_resume(pending.handle);
    value.resume_pending();
    ASTIA_CHECK(resumed);

    ASTIA_CHECK(value.park_unless_woken());
    ASTIA_CHECK(value.state() == astia::proc::thread_state::blocked);
}

ASTIA_TEST(thread_cancellation_roundtrip) {
    astia::proc::thread value(nullptr, 4);

    ASTIA_CHECK(!value.cancellation_pending());
    ASTIA_CHECK(!value.request_cancellation());
    ASTIA_CHECK(value.cancellation_pending());
    value.clear_cancellation();
    ASTIA_CHECK(!value.cancellation_pending());
}

// Cancel before the waiter publishes: the arm must refuse to block and must
// withdraw the continuation, otherwise the waiter would park with nobody left
// to wake it.
ASTIA_TEST(thread_cancel_before_arm_refuses_the_park) {
    astia::proc::thread value(nullptr, 5);

    bool resumed = false;

    probe pending = resume_probe(resumed);

    ASTIA_CHECK(!value.request_cancellation());
    ASTIA_CHECK(!value.arm_park_unless_cancelled(pending.handle));
    ASTIA_CHECK(value.state() != astia::proc::thread_state::blocked);
    ASTIA_CHECK(!value.wake_wait());
    ASTIA_CHECK(!value.park_unless_woken());
    ASTIA_CHECK(!resumed);
}

// Cancel after the waiter publishes: the arm committed the park under the
// park lock, so the cancellation request must report the parked thread and
// leave its continuation for the caller to wake.
ASTIA_TEST(thread_cancel_after_arm_reports_the_parked_waiter) {
    astia::proc::thread value(nullptr, 6);

    bool resumed = false;

    probe pending = resume_probe(resumed);

    ASTIA_CHECK(value.arm_park_unless_cancelled(pending.handle));
    ASTIA_CHECK(value.state() == astia::proc::thread_state::blocked);
    ASTIA_CHECK(value.request_cancellation());
    ASTIA_CHECK(value.wake_wait());

    value.resume_pending();

    ASTIA_CHECK(resumed);
}

// The generic park must also observe a cancellation that lands after the
// run_task check and before the thread actually yields.
ASTIA_TEST(thread_park_after_cancel_is_refused) {
    astia::proc::thread value(nullptr, 7);

    ASTIA_CHECK(!value.request_cancellation());
    ASTIA_CHECK(!value.park_unless_woken());
    ASTIA_CHECK(value.state() != astia::proc::thread_state::blocked);
}

// A wake that lands before a futex park arms its continuation must refuse
// the park once instead of being overwritten: the waiter would otherwise
// suspend with the wake already spent and no future waker.
ASTIA_TEST(thread_wake_before_arm_wait_refuses_the_park_once) {
    astia::proc::thread value(nullptr, 9);

    bool resumed = false;

    probe pending = resume_probe(resumed);

    ASTIA_CHECK(!value.wake_wait());
    ASTIA_CHECK(!value.arm_wait(pending.handle));
    ASTIA_CHECK(value.state() != astia::proc::thread_state::blocked);

    ASTIA_CHECK(value.arm_wait(pending.handle));
    ASTIA_CHECK(value.wake_wait());

    value.resume_pending();

    ASTIA_CHECK(resumed);
}

// A cancellation that lands before the futex arm must refuse the park: the
// canceller saw a running thread and will not send a wake, so parking would
// leave the waiter with no future waker.
ASTIA_TEST(thread_cancel_before_arm_wait_refuses_the_park) {
    astia::proc::thread value(nullptr, 10);

    bool resumed = false;

    probe pending = resume_probe(resumed);

    ASTIA_CHECK(!value.request_cancellation());
    ASTIA_CHECK(!value.arm_wait(pending.handle));
    ASTIA_CHECK(value.state() != astia::proc::thread_state::blocked);
    ASTIA_CHECK(!value.wake_wait());

    ASTIA_CHECK(!resumed);
}

// A non-cancellation-point futex wait arms despite the pending request; the
// scheduler's park then commits the block and the request is delivered at
// the thread's next cancellation point.
ASTIA_TEST(thread_arm_wait_ignoring_cancellation_arms) {
    astia::proc::thread value(nullptr, 11);

    bool resumed = false;

    probe pending = resume_probe(resumed);

    ASTIA_CHECK(!value.request_cancellation());
    ASTIA_CHECK(value.arm_wait(pending.handle, false));
    ASTIA_CHECK(value.wake_wait());

    value.resume_pending();

    ASTIA_CHECK(resumed);
}

// A parked thread whose state word was left at running (a stale wake) must
// still get a run slot when a resume is queued for it: the "already
// dispatched" shortcut would otherwise strand it forever.
ASTIA_TEST(thread_wake_of_parked_running_thread_still_admits) {
    astia::proc::thread value(nullptr, 13);

    bool resumed = false;

    probe pending = resume_probe(resumed);

    ASTIA_CHECK(value.arm_park_unless_cancelled(pending.handle));
    value.request_resume(pending.handle);
    value.state(astia::proc::thread_state::running);
    ASTIA_CHECK(value.has_pending_resume());

    bool admitted = false;

    const bool woken =
        astia::proc::wake_thread(&value, [&admitted](astia::proc::thread*) {
            admitted = true;

            return true;
        });

    ASTIA_CHECK(woken);
    ASTIA_CHECK(admitted);
    ASTIA_CHECK(value.state() == astia::proc::thread_state::runnable);

    value.resume_pending();
    ASTIA_CHECK(resumed);
}

// A genuinely running thread with a queued resume must NOT be enqueued: it
// already has a CPU, and queueing it again would run it twice (the "both
// running and enqueued" double accounting).
ASTIA_TEST(thread_running_with_queued_resume_is_not_admitted) {
    astia::proc::thread value(nullptr, 14);

    bool resumed = false;

    probe pending = resume_probe(resumed);

    value.request_resume(pending.handle);
    value.state(astia::proc::thread_state::running);
    ASTIA_CHECK(value.has_pending_resume());
    ASTIA_CHECK(!value.parked());

    bool admitted = false;

    const bool woken =
        astia::proc::wake_thread(&value, [&admitted](astia::proc::thread*) {
            admitted = true;

            return true;
        });

    ASTIA_CHECK(woken);
    ASTIA_CHECK(!admitted);
}

// Two wakes in a row: the first hands the continuation to the scheduler and
// the second finds nothing armed, so it must be remembered for the next arm
// instead of being dropped.
ASTIA_TEST(thread_second_wake_is_remembered_for_the_next_arm) {
    astia::proc::thread value(nullptr, 12);

    bool resumed = false;

    probe pending = resume_probe(resumed);

    ASTIA_CHECK(value.arm_park_unless_cancelled(pending.handle));
    ASTIA_CHECK(value.wake_wait());
    ASTIA_CHECK(!value.wake_wait());

    value.resume_pending();
    ASTIA_CHECK(resumed);

    ASTIA_CHECK(!value.arm_park_unless_cancelled(pending.handle));
    ASTIA_CHECK(value.state() != astia::proc::thread_state::blocked);
}

// A wake that lands before the waiter publishes its continuation (another
// CPU, a signal delivered between the state scan and the arm) must not be
// lost: the arm refuses to park once, the loop re-scans, and the next arm
// parks normally.
ASTIA_TEST(thread_wake_before_arm_refuses_the_park_once) {
    astia::proc::thread value(nullptr, 8);

    bool resumed = false;

    probe pending = resume_probe(resumed);

    ASTIA_CHECK(!value.wake_wait());
    ASTIA_CHECK(!value.arm_park_unless_cancelled(pending.handle));
    ASTIA_CHECK(value.state() != astia::proc::thread_state::blocked);
    ASTIA_CHECK(!resumed);

    ASTIA_CHECK(value.arm_park_unless_cancelled(pending.handle));
    ASTIA_CHECK(value.state() == astia::proc::thread_state::blocked);
    ASTIA_CHECK(value.wake_wait());

    value.resume_pending();

    ASTIA_CHECK(resumed);
}
