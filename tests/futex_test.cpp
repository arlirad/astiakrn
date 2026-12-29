#include <astia/arch/context.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/phys_region.hpp>

#include "../src/ipc/futex.hpp"
#include "../src/proc/process.hpp"
#include "../src/proc/thread.hpp"
#include "support/test.hpp"

using astia::i64;
using astia::u32;
using astia::u64;

namespace astia::arch {
    struct context {};

    context* context_create() {
        return nullptr;
    }

    void context_destroy(context*) {}

    u64 timer_ticks() {
        return 0;
    }

    u32 timer_hz() {
        return 1;
    }

    u64 timer_ticks();

    u64 timer_ns() {
        const u32 hz = timer_hz();

        return hz == 0 ? 0 : (timer_ticks() * 1'000'000'000ull) / hz;
    }

    u32 timer_resolution_ns() {
        const u32 hz = timer_hz();

        return hz == 0 ? 0 : (1'000'000'000u + hz - 1) / hz;
    }
} // namespace astia::arch

namespace astia::mm::heap {
    void free(void*) {}
} // namespace astia::mm::heap

namespace astia::mm {
    bool phys_region::release_range(usz, usz) {
        return true;
    }
} // namespace astia::mm

namespace astia::core {
    __attribute__((weak)) void cancel_resume(std::coroutine_handle<>, u64) {}
} // namespace astia::core

namespace astia::proc::scheduler {
    bool wake(thread*) {
        return true;
    }
} // namespace astia::proc::scheduler

namespace astia::proc {
    mm::shptr<thread> process::retain_thread(thread* value) {
        return mm::shptr<thread>::borrowed(value);
    }
} // namespace astia::proc

namespace {
    astia::proc::thread* make_thread(astia::proc::tid_t id) {
        return new astia::proc::thread(nullptr, id);
    }

    astia::u64 address_of(astia::u32& word) {
        return static_cast<astia::u64>(reinterpret_cast<astia::usz>(&word));
    }
} // namespace

ASTIA_TEST(futex_signal_wake_completion_removes_the_waiter) {
    using namespace astia::proc;

    detail::futex_test_reset();

    auto*      target = make_thread(1);
    astia::u32 word{};

    {
        auto operation =
            detail::futex_test_wait(target, &word, 0, address_of(word), 1000);

        ASTIA_CHECK(operation.resume());
        ASTIA_CHECK(!operation.done());
        ASTIA_CHECK(detail::futex_test_waiter_count() == 1);

        ASTIA_CHECK(target->wake_wait());
        target->resume_pending();

        ASTIA_CHECK(operation.done());
        ASTIA_CHECK(!operation.failed());
        ASTIA_CHECK(*operation.value() == 0);
        ASTIA_CHECK(detail::futex_test_waiter_count() == 0);
    }

    detail::futex_test_expire(1000);
    ASTIA_CHECK(detail::futex_test_wake(address_of(word), 1) == 0);
    ASTIA_CHECK(detail::futex_test_waiter_count() == 0);

    delete target;
}

ASTIA_TEST(futex_cancel_detach_then_wake_does_not_touch_the_freed_result) {
    using namespace astia::proc;

    detail::futex_test_reset();

    auto*      target = make_thread(2);
    astia::u32 word{};

    {
        auto operation =
            detail::futex_test_wait(target, &word, 0, address_of(word), 1000, true);

        ASTIA_CHECK(operation.resume());
        ASTIA_CHECK(!operation.done());
        ASTIA_CHECK(detail::futex_test_waiter_count() == 1);

        ASTIA_CHECK(futex_cancel_thread(target) == futex_cancel_result::interrupted);
        ASTIA_CHECK(detail::futex_test_waiter_count() == 0);

        target->resume_pending();

        ASTIA_CHECK(operation.done());
        ASTIA_CHECK(!operation.failed());
        ASTIA_CHECK(*operation.value() == -EINTR);
        ASTIA_CHECK(detail::futex_test_waiter_count() == 0);
    }

    detail::futex_test_expire(1000);
    ASTIA_CHECK(detail::futex_test_wake(address_of(word), 1) == 0);
    ASTIA_CHECK(!detail::futex_test_detach(target));

    delete target;
}

ASTIA_TEST(futex_stale_registration_cannot_clear_a_reused_slot) {
    using namespace astia::proc;

    detail::futex_test_reset();

    auto*      first  = make_thread(3);
    auto*      second = make_thread(4);
    astia::u32 word{};
    i64*       first_result  = new i64{0};
    i64*       second_result = new i64{0};

    detail::futex_test_registration first_registration;
    detail::futex_test_registration second_registration;

    ASTIA_CHECK(detail::futex_test_park(first_registration, first, first_result,
                                        address_of(word), 0, 1000));
    ASTIA_CHECK(detail::futex_test_complete(first_registration, first));

    ASTIA_CHECK(detail::futex_test_park(second_registration, second, second_result,
                                        address_of(word), 0, 1000));
    ASTIA_CHECK(first_registration.ticket != second_registration.ticket);
    ASTIA_CHECK(!detail::futex_test_complete(first_registration, first));
    ASTIA_CHECK(detail::futex_test_waiter_count() == 1);

    ASTIA_CHECK(detail::futex_test_complete(second_registration, second));
    ASTIA_CHECK(detail::futex_test_waiter_count() == 0);

    delete first_result;
    delete second_result;
    delete first;
    delete second;
}

ASTIA_TEST(futex_deferred_cancel_keeps_the_ticket_registration) {
    using namespace astia::proc;

    detail::futex_test_reset();

    auto*      target = make_thread(5);
    astia::u32 word{};
    i64*       result = new i64{0};

    detail::futex_test_registration registration;

    ASTIA_CHECK(detail::futex_test_park(registration, target, result, address_of(word), 0,
                                        1000, false));
    ASTIA_CHECK(futex_cancel_thread(target) == futex_cancel_result::deferred);
    ASTIA_CHECK(*result == 0);
    ASTIA_CHECK(detail::futex_test_waiter_count() == 1);

    ASTIA_CHECK(detail::futex_test_complete(registration, target));
    ASTIA_CHECK(detail::futex_test_waiter_count() == 0);

    delete result;

    result = new i64{0};

    ASTIA_CHECK(detail::futex_test_park(registration, target, result, address_of(word), 0,
                                        1000, true));
    ASTIA_CHECK(futex_cancel_thread(target) == futex_cancel_result::interrupted);
    ASTIA_CHECK(*result == -EINTR);
    ASTIA_CHECK(detail::futex_test_waiter_count() == 0);

    delete result;
    delete target;
}

// A request that is already pending when a non-cancellable wait starts must
// not abort it: the waiter still registers and only completes through a real
// wake, delivering the request at the thread's next cancellation point.
ASTIA_TEST(futex_pending_cancel_before_wait_does_not_abort_it) {
    using namespace astia::proc;

    detail::futex_test_reset();

    auto*      target = make_thread(6);
    astia::u32 word{};

    ASTIA_CHECK(!target->request_cancellation());
    ASTIA_CHECK(target->cancellation_pending());

    auto operation =
        detail::futex_test_wait(target, &word, 0, address_of(word), 1000, false);

    ASTIA_CHECK(operation.resume());
    ASTIA_CHECK(!operation.done());
    ASTIA_CHECK(detail::futex_test_waiter_count() == 1);

    ASTIA_CHECK(target->wake_wait());
    target->resume_pending();

    ASTIA_CHECK(operation.done());
    ASTIA_CHECK(!operation.failed());
    ASTIA_CHECK(*operation.value() == 0);
    ASTIA_CHECK(detail::futex_test_waiter_count() == 0);

    delete target;
}

ASTIA_TEST(futex_repeated_signal_and_cancel_cycles_leave_no_waiter) {
    using namespace astia::proc;

    detail::futex_test_reset();

    auto* target = make_thread(5);

    for (u32 cycle = 0; cycle < 64; ++cycle) {
        astia::u32 word{};

        u64 deadline = static_cast<u64>(cycle) + 1;

        {
            auto operation =
                detail::futex_test_wait(target, &word, 0, address_of(word), deadline);

            ASTIA_CHECK(operation.resume());
            ASTIA_CHECK(target->wake_wait());
            target->resume_pending();
            ASTIA_CHECK(operation.done());
            ASTIA_CHECK(*operation.value() == 0);
        }

        detail::futex_test_expire(deadline);
        ASTIA_CHECK(detail::futex_test_wake(address_of(word), 1) == 0);

        {
            auto operation = detail::futex_test_wait(target, &word, 0, address_of(word),
                                                     deadline, true);

            ASTIA_CHECK(operation.resume());
            ASTIA_CHECK(futex_cancel_thread(target) == futex_cancel_result::interrupted);
            target->resume_pending();
            ASTIA_CHECK(operation.done());
            ASTIA_CHECK(*operation.value() == -EINTR);
        }

        detail::futex_test_expire(deadline);
        ASTIA_CHECK(detail::futex_test_waiter_count() == 0);
    }

    delete target;
}

// A wake that lands between the bucket registration and the park's arm must
// refuse the park instead of being overwritten.  A process-wide exit or kill
// wakes threads without taking the bucket lock, so it can hit exactly this
// window; the waiter would then suspend with the wake already spent and no
// future waker (futex_tick has already unlinked it if it was the timer).
ASTIA_TEST(futex_wake_before_park_arm_is_not_lost) {
    using namespace astia::proc;

    detail::futex_test_reset();

    auto*      target = make_thread(7);
    astia::u32 word{};

    detail::futex_test_set_pre_arm([](thread& waiter) { (void) waiter.wake_wait(); });

    auto operation = detail::futex_test_wait(target, &word, 0, address_of(word), 1000);

    ASTIA_CHECK(operation.resume());

    detail::futex_test_set_pre_arm(nullptr);

    const bool completed = operation.done();

    ASTIA_CHECK(completed);

    if (!completed) {
        // Pre-fix cleanup: the arm overwrote the wake, so deliver it now.
        ASTIA_CHECK(target->wake_wait());
        target->resume_pending();
    }

    ASTIA_CHECK(!operation.failed());
    ASTIA_CHECK(*operation.value() == 0);
    ASTIA_CHECK(detail::futex_test_waiter_count() == 0);

    delete target;
}

// The same window with a cancellation: request_cancellation() saw a running
// thread, so no wake follows.  The arm must refuse the park and the wait must
// report -EINTR instead of sleeping.
ASTIA_TEST(futex_cancel_before_park_arm_is_not_lost) {
    using namespace astia::proc;

    detail::futex_test_reset();

    auto*      target = make_thread(8);
    astia::u32 word{};

    detail::futex_test_set_pre_arm(
        [](thread& waiter) { (void) waiter.request_cancellation(); });

    auto operation =
        detail::futex_test_wait(target, &word, 0, address_of(word), 1000, true);

    ASTIA_CHECK(operation.resume());

    detail::futex_test_set_pre_arm(nullptr);

    const bool completed = operation.done();

    ASTIA_CHECK(completed);

    if (!completed) {
        // Pre-fix cleanup: the arm overwrote the park, so wake it now.
        ASTIA_CHECK(target->wake_wait());
        target->resume_pending();
    }

    ASTIA_CHECK(!operation.failed());
    ASTIA_CHECK(*operation.value() == -EINTR);
    ASTIA_CHECK(detail::futex_test_waiter_count() == 0);

    delete target;
}
