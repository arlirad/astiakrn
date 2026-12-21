#include "futex.hpp"

#include <astia/api/errno.h>
#include <astia/api/syscalls.h>
#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/log.hpp>
#include <astia/mm/heap.hpp>
#include <astia/resource_limits.hpp>

#include "../proc/proc.hpp"
#include "scheduler.hpp"
#include "user_mem.hpp"

#include <limits.h>

namespace astia::proc {
    namespace {
        inline constexpr u32 futex_capacity     = resource_limits::queue::futex_waiters;
        inline constexpr u32 futex_bucket_count = resource_limits::queue::futex_buckets;
        inline constexpr u32 futex_bucket_capacity = futex_capacity / futex_bucket_count;
        static_assert(futex_capacity % futex_bucket_count == 0);

        struct futex_waiter {
            process*                            owner   = nullptr;
            u64                                 address = 0;
            bool                                shared  = false;
            mm::shptr<mm::phys_region_identity> identity;
            mm::phys_region*                    backing            = nullptr;
            usz                                 page               = 0;
            usz                                 offset             = 0;
            u64                                 deadline           = 0;
            bool                                cancellation_point = false;
            i64*                                result             = nullptr;
            u64                                 ticket             = 0;
            mm::shptr<process>                  owner_ref;
            mm::shptr<thread>                   value;
            /// Control-block address recorded when the waiter was published;
            /// a mismatch at expiry means something wrote the shptr after it
            /// was installed (diagnostic for the corrupt-shptr panic).
            u64 published_control = 0;

            void release_shared_mapping() {
                mm::phys_region* region = backing;

                backing = nullptr;

                if (region != nullptr)
                    region->release_range(page, 1);

                identity = {};
                page     = 0;
                offset   = 0;
            }
        };

        struct futex_bucket {
            futex_waiter   waiters[futex_bucket_capacity]{};
            core::spinlock lock;
        };

        struct futex_registration {
            u64 ticket = 0;
            u32 slot   = futex_bucket_capacity;

            bool valid() const {
                return ticket != 0 && slot < futex_bucket_capacity;
            }
        };

        // Function-local so the kernel keeps no .init_array entry for the
        // destructor registration: the bucket table lives for the whole kernel.
        auto& buckets() {
            static futex_bucket value[futex_bucket_count]{};

            return value;
        }

        u32 waiter_count           = 0;
        alignas(8) u64 next_ticket = 0;

        bool publish_waiter(futex_bucket& bucket, futex_waiter&& value,
                            futex_registration& registration) {
            u32 slot = futex_bucket_capacity;

            for (u32 i = 0; i < futex_bucket_capacity; ++i) {
                if (!bucket.waiters[i].value) {
                    slot = i;

                    break;
                }
            }

            if (slot == futex_bucket_capacity)
                return false;

            const u64 ticket = astia::atomic_ref<u64>(next_ticket)
                                   .fetch_add(1, astia::memory_order::relaxed) +
                               1;

            value.ticket         = ticket;
            bucket.waiters[slot] = static_cast<futex_waiter&&>(value);
            bucket.waiters[slot].published_control =
                reinterpret_cast<u64>(bucket.waiters[slot].value.control());

            // A control block always comes from the kernel heap: anything
            // else means the shptr was already garbage before it was
            // installed, which the post-publish comparison cannot see.
            if (!mm::heap::contains(bucket.waiters[slot].value.control())) {
                static bool reported = false;
                if (!reported) {
                    reported = true;

                    log::print(
                        log::level::error,
                        "futex: waiter published with non-heap control "
                        "slot=%u control=%llx owner=%llx address=%llx",
                        slot, reinterpret_cast<u64>(bucket.waiters[slot].value.control()),
                        reinterpret_cast<u64>(bucket.waiters[slot].owner),
                        bucket.waiters[slot].address);
                }
            }

            registration = {ticket, slot};

            return true;
        }

        bool complete_waiter(futex_bucket& bucket, const futex_registration& registration,
                             thread* self) {
            if (!registration.valid())
                return false;

            auto& waiter = bucket.waiters[registration.slot];

            if (waiter.ticket != registration.ticket || !waiter.value ||
                waiter.value.get() != self)
                return false;

            waiter.release_shared_mapping();

            waiter = {};

            astia::atomic_ref<u32>(waiter_count)
                .fetch_sub(1, astia::memory_order::acq_rel);

            return true;
        }

        bool futex_word_aligned(u64 address) {
            return (address & (alignof(u32) - 1)) == 0;
        }

        futex_bucket& bucket_for_private(u64 address) {
            const u32 hash = static_cast<u32>((address >> 2) % futex_bucket_count);

            return buckets()[hash];
        }

        futex_bucket&
        bucket_for_shared(const mm::shptr<mm::phys_region_identity>& identity, usz page,
                          usz offset) {
            const u64 value = reinterpret_cast<u64>(identity.get()) +
                              static_cast<u64>(page) * 1315423911ull + offset;

            return buckets()[static_cast<u32>((value >> 2) % futex_bucket_count)];
        }

        bool shared_match(const futex_waiter&                        waiter,
                          const mm::shptr<mm::phys_region_identity>& identity, usz page,
                          usz offset) {
            return waiter.shared && waiter.identity.get() == identity.get() &&
                   waiter.page == page && waiter.offset == offset;
        }

        u64 monotonic_now_ns() {
            const u64 hz = arch::timer_hz();
            if (hz == 0)
                return 0;

            const u64 ticks = arch::timer_ticks();

            return (ticks / hz) * nanoseconds_per_second +
                   (ticks % hz) * nanoseconds_per_second / hz;
        }

        bool reserve_waiter() {
            u32 count =
                astia::atomic_ref<u32>(waiter_count).load(astia::memory_order::relaxed);

            while (count < futex_capacity &&
                   !astia::atomic_ref<u32>(waiter_count)
                        .compare_exchange_strong(count, count + 1,
                                                 astia::memory_order::acq_rel,
                                                 astia::memory_order::relaxed)) {
            }

            return count < futex_capacity;
        }

        /// Parks a registered futex waiter.  The caller holds the bucket
        /// lock and has interrupts masked; arming the continuation under
        /// that lock closes the register-vs-wake race, then both are
        /// released before the coroutine suspends.
        ///
        /// arm_wait() can refuse the park when a wake (a process-wide exit
        /// or kill, which does not take the bucket lock) or a cancellation
        /// landed first.  In that case the wait must not suspend: the wake is
        /// already spent, so the caller resumes in the finish block, re-takes
        /// the bucket and completes its registration.
        struct futex_park {
            thread&                self;
            core::spinlock_guard&  bucket_lock;
            arch::interrupt_guard& gate;
            bool                   cancellation_point;

            bool await_ready() const {
                return false;
            }

            bool await_suspend(std::coroutine_handle<> continuation) {
#if defined(ASTIA_FUTEX_HOST_TEST)
                if (detail::futex_test_pre_arm_hook != nullptr)
                    detail::futex_test_pre_arm_hook(self);
#endif

                const bool parked = self.arm_wait(continuation, cancellation_point);

                if (!parked && self.state() == thread_state::blocked)
                    self.state(thread_state::running);

                bucket_lock.unlock();
                gate.unlock();

                return parked;
            }

            void await_resume() {}
        };

        void wake_futex_waiter(thread* waiter) {
            if (waiter->wake_wait())
                (void) scheduler::wake(waiter);
        }

        /// Detaches the first waiter belonging to `target`.  With
        /// `cancellation_points_only`, a waiter that did not opt in to
        /// cancellation is left registered and reported through `deferred`:
        /// a cancel request must not tear down a wait that is not a
        /// cancellation point.  A detached waiter completes with `result`.
        bool detach_waiter(thread* target, i64 result, bool cancellation_points_only,
                           bool& deferred) {
            deferred = false;

            if (target == nullptr)
                return false;

            mm::shptr<thread> wake;

            {
                arch::interrupt_guard gate;

                for (u32 bucket_index = 0; bucket_index < futex_bucket_count;
                     ++bucket_index) {
                    auto& bucket = buckets()[bucket_index];

                    core::spinlock_guard lock(bucket.lock);

                    for (u32 i = 0; i < futex_bucket_capacity; ++i) {
                        auto& waiter = bucket.waiters[i];

                        if (!waiter.value || waiter.value.get() != target)
                            continue;

                        if (cancellation_points_only && !waiter.cancellation_point) {
                            deferred = true;

                            continue;
                        }

                        if (waiter.result != nullptr)
                            *waiter.result = result;

                        wake = waiter.value;

                        waiter.release_shared_mapping();

                        waiter = {};

                        astia::atomic_ref<u32>(waiter_count)
                            .fetch_sub(1, astia::memory_order::acq_rel);
                        break;
                    }

                    if (wake)
                        break;
                }
            }

            if (!wake)
                return false;

            wake_futex_waiter(wake.get());

            return true;
        }
    } // namespace

    bool futex_interrupt_process(process* owner, signal_number signal) {
        if (owner == nullptr || !valid_signal(signal))
            return false;

        mm::shptr<thread> wake;

        {
            arch::interrupt_guard gate;

            for (u32 bucket_index = 0; bucket_index < futex_bucket_count;
                 ++bucket_index) {
                auto& bucket = buckets()[bucket_index];

                core::spinlock_guard lock(bucket.lock);

                for (u32 i = 0; i < futex_bucket_capacity; ++i) {
                    auto& waiter = bucket.waiters[i];

                    if (!waiter.value || waiter.owner != owner ||
                        (waiter.value->signals().blocked() & signal_bit(signal)) != 0)
                        continue;

                    if (waiter.result != nullptr)
                        *waiter.result = -EINTR;

                    wake = waiter.value;

                    waiter.release_shared_mapping();

                    waiter = {};

                    astia::atomic_ref<u32>(waiter_count)
                        .fetch_sub(1, astia::memory_order::acq_rel);
                    break;
                }

                if (wake)
                    break;
            }
        }

        if (!wake)
            return false;

        wake_futex_waiter(wake.get());

        return true;
    }

    bool futex_interrupt_thread(thread* target) {
        bool deferred = false;

        return detach_waiter(target, -EINTR, false, deferred);
    }

    futex_cancel_result futex_cancel_thread(thread* target) {
        bool deferred = false;

        if (detach_waiter(target, -EINTR, true, deferred))
            return futex_cancel_result::interrupted;

        return deferred ? futex_cancel_result::deferred
                        : futex_cancel_result::not_waiting;
    }

    namespace {
        core::task<i64> futex_wait_locked(u64 address, u32 expected, u64 deadline,
                                          bool cancellation_point, bool shared,
                                          process* owner, thread* self,
                                          mm::shptr<process> owner_ref,
                                          mm::shptr<thread> fallback_retained, u32* word,
                                          shared_futex_mapping* shared_mapping) {
            i64 result = 0;

            arch::interrupt_guard gate;

            auto& bucket =
                shared ? bucket_for_shared(shared_mapping->identity, shared_mapping->page,
                                           shared_mapping->offset)
                       : bucket_for_private(address);

            core::spinlock_guard lock(bucket.lock);

            if (astia::atomic_ref<u32>(*word).load(astia::memory_order::seq_cst) !=
                expected) {
                if (shared_mapping != nullptr)
                    shared_mapping->release();

                co_return -EAGAIN;
            }

            if (cancellation_point && self->cancellation_pending()) {
                if (shared_mapping != nullptr)
                    shared_mapping->release();

                co_return -EINTR;
            }

            if (deadline != 0 && deadline <= monotonic_now_ns()) {
                if (shared_mapping != nullptr)
                    shared_mapping->release();

                co_return -ETIMEDOUT;
            }

            if (!reserve_waiter()) {
                if (shared_mapping != nullptr)
                    shared_mapping->release();

                co_return -EAGAIN;
            }

            mm::shptr<thread> retained =
                owner != nullptr ? owner->retain_thread(self)
                                 : static_cast<mm::shptr<thread>&&>(fallback_retained);

            if (!retained || retained.get() != self) {
                astia::atomic_ref<u32>(waiter_count)
                    .fetch_sub(1, astia::memory_order::acq_rel);

                if (shared_mapping != nullptr)
                    shared_mapping->release();

                co_return -EAGAIN;
            }

            futex_waiter       value{};
            futex_registration registration;

            value.owner   = owner;
            value.address = address;
            value.shared  = shared;

            if (shared) {
                value.identity = static_cast<mm::shptr<mm::phys_region_identity>&&>(
                    shared_mapping->identity);
                value.backing           = shared_mapping->backing;
                value.page              = shared_mapping->page;
                value.offset            = shared_mapping->offset;
                shared_mapping->backing = nullptr;
            }

            value.deadline           = deadline;
            value.cancellation_point = cancellation_point;
            value.result             = &result;
            value.owner_ref          = static_cast<mm::shptr<process>&&>(owner_ref);
            value.value              = static_cast<mm::shptr<thread>&&>(retained);

            if (!publish_waiter(bucket, static_cast<futex_waiter&&>(value),
                                registration)) {
                astia::atomic_ref<u32>(waiter_count)
                    .fetch_sub(1, astia::memory_order::acq_rel);

                if (shared_mapping != nullptr)
                    shared_mapping->release();

                co_return -EAGAIN;
            }

            self->state(thread_state::blocked);

            if (cancellation_point && self->cancellation_pending()) {
                (void) complete_waiter(bucket, registration, self);
                self->state(thread_state::running);

                if (shared_mapping != nullptr)
                    shared_mapping->release();

                co_return -EINTR;
            }

            if (shared_mapping != nullptr)
                shared_mapping->release();

            co_await futex_park{*self, lock, gate, cancellation_point};

            i64 completed = 0;

            {
                arch::interrupt_guard finish_gate;
                core::spinlock_guard  finish_lock(bucket.lock);

                (void) complete_waiter(bucket, registration, self);

                completed = result;
            }

            // A cancellation that arrived while this wait was being set up
            // (so the arm refused to park) has no waker to carry -EINTR into
            // `result`.  Report it here; the request stays pending for the
            // normal cancellation-point bookkeeping.
            if (completed == 0 && cancellation_point && self->cancellation_pending())
                completed = -EINTR;

            co_return completed;
        }
    } // namespace

    core::task<i64> futex_wait(u64 address, u32 expected, u64 timeout,
                               bool cancellation_point, bool shared) {
        if (!futex_word_aligned(address))
            co_return -EINVAL;

        auto* owner = current_process();
        auto* self  = current_thread();

        if (owner == nullptr || self == nullptr)
            co_return -EFAULT;

        const auto validated = sys::user_ptr<u32>(address).validate();
        if (!validated)
            co_return -EFAULT;

        shared_futex_mapping shared_mapping;

        if (shared) {
            const i32 resolved = owner->resolve_shared_futex(address, shared_mapping);
            if (resolved < 0)
                co_return resolved;
        }

        auto owner_ref = retain_process(owner->pid());
        if (!owner_ref) {
            shared_mapping.release();

            co_return -EFAULT;
        }

        auto* word = shared ? shared_mapping.word : validated.value.get();

        if (cancellation_point && self->cancellation_pending()) {
            shared_mapping.release();

            co_return -EINTR;
        }

        u64 deadline = 0;

        if (timeout != 0) {
            astia_timespec abstime{};
            const auto timeout_range = sys::user_ptr<astia_timespec>(timeout).validate();

            if (!timeout_range || !sys::copy_in(&abstime, timeout_range.value.bytes())) {
                shared_mapping.release();

                co_return -EFAULT;
            }

            if (abstime.tv_sec < 0 || abstime.tv_nsec < 0 ||
                abstime.tv_nsec >= static_cast<i64>(nanoseconds_per_second)) {
                shared_mapping.release();

                co_return -EINVAL;
            }

            const u64 now = monotonic_now_ns();

            if (now == 0 || static_cast<u64>(abstime.tv_sec) >
                                (UINT64_MAX - static_cast<u64>(abstime.tv_nsec)) /
                                    nanoseconds_per_second) {
                shared_mapping.release();

                co_return -EINVAL;
            }

            deadline = static_cast<u64>(abstime.tv_sec) * nanoseconds_per_second +
                       static_cast<u64>(abstime.tv_nsec);
            if (deadline <= now) {
                shared_mapping.release();

                co_return -ETIMEDOUT;
            }
        }

        auto waited = co_await futex_wait_locked(
            address, expected, deadline, cancellation_point, shared, owner, self,
            static_cast<mm::shptr<process>&&>(owner_ref), mm::shptr<thread>{}, word,
            &shared_mapping);

        co_return waited ? waited.value : error_errno(waited.error);
    }

    i64 futex_wake(u64 address, u32 count, bool shared) {
        if (!futex_word_aligned(address))
            return -EINVAL;

        auto* owner = current_process();

        if (owner == nullptr || !sys::user_ptr<u32>(address).validate())
            return -EFAULT;

        shared_futex_mapping shared_mapping;

        if (shared) {
            const i32 resolved = owner->resolve_shared_futex(address, shared_mapping);
            if (resolved < 0)
                return resolved;
        }

        arch::interrupt_guard gate;
        mm::shptr<thread>     wake_list[futex_bucket_capacity];

        u32 wake_count = 0;

        auto& bucket = shared
                           ? bucket_for_shared(shared_mapping.identity,
                                               shared_mapping.page, shared_mapping.offset)
                           : bucket_for_private(address);

        {
            core::spinlock_guard lock(bucket.lock);

            for (u32 i = 0; i < futex_bucket_capacity && wake_count < count; ++i) {
                auto& waiter = bucket.waiters[i];

                if (!waiter.value ||
                    (shared ? !shared_match(waiter, shared_mapping.identity,
                                            shared_mapping.page, shared_mapping.offset)
                            : waiter.shared || waiter.owner != owner ||
                                  waiter.address != address))
                    continue;

                wake_list[wake_count++] = waiter.value;

                waiter.release_shared_mapping();

                bucket.waiters[i] = {};

                astia::atomic_ref<u32>(waiter_count)
                    .fetch_sub(1, astia::memory_order::acq_rel);
            }
        }

        shared_mapping.release();

        // Do not enter the scheduler while holding a futex bucket lock: the
        // scheduler may indirectly contend with another futex operation.
        for (u32 i = 0; i < wake_count; ++i) {
            wake_futex_waiter(wake_list[i].get());
        }

        // FUTEX_WAKE reports matching waiters removed from this bucket.  It
        // must not depend on whether enqueue() accepted a request for a
        // waiter that has already been made runnable by another path.
        return static_cast<i64>(wake_count);
    }

    void futex_remove_process(process* owner) {
        if (owner == nullptr)
            return;

        arch::interrupt_guard gate;

        for (u32 bucket_index = 0; bucket_index < futex_bucket_count; ++bucket_index) {
            auto& bucket = buckets()[bucket_index];

            core::spinlock_guard lock(bucket.lock);

            for (u32 i = 0; i < futex_bucket_capacity; ++i) {
                if (bucket.waiters[i].value && bucket.waiters[i].owner == owner) {
                    bucket.waiters[i].release_shared_mapping();

                    bucket.waiters[i] = {};

                    astia::atomic_ref<u32>(waiter_count)
                        .fetch_sub(1, astia::memory_order::acq_rel);
                }
            }
        }
    }

    namespace {
        void expire_waiters(u64 now) {
            arch::interrupt_guard gate;

            for (u32 bucket_index = 0; bucket_index < futex_bucket_count;
                 ++bucket_index) {
                mm::shptr<thread> wake_list[futex_bucket_capacity];

                u32 wake_count = 0;

                auto& bucket = buckets()[bucket_index];

                {
                    core::spinlock_guard lock(bucket.lock);

                    for (u32 i = 0; i < futex_bucket_capacity; ++i) {
                        auto& waiter = bucket.waiters[i];

                        // A control pointer that moved since publish means
                        // the shptr was overwritten in place; dereferencing
                        // it is exactly the corrupt-shptr panic.  Report the
                        // slot once and skip it instead.
                        const u64 control = reinterpret_cast<u64>(waiter.value.control());

                        if (control != waiter.published_control) {
                            static bool reported = false;
                            if (!reported) {
                                reported = true;

                                log::print(log::level::error,
                                           "futex: waiter control changed bucket=%u "
                                           "slot=%u published=%llx now=%llx owner=%llx "
                                           "address=%llx ticket=%llu",
                                           bucket_index, i, waiter.published_control,
                                           control, reinterpret_cast<u64>(waiter.owner),
                                           waiter.address, waiter.ticket);
                            }

                            continue;
                        }

                        if (!waiter.value || waiter.deadline == 0 ||
                            waiter.deadline > now)
                            continue;

                        if (waiter.result != nullptr)
                            *waiter.result = -ETIMEDOUT;

                        wake_list[wake_count++] = waiter.value;

                        waiter.release_shared_mapping();

                        waiter = {};

                        astia::atomic_ref<u32>(waiter_count)
                            .fetch_sub(1, astia::memory_order::acq_rel);
                    }
                }

                for (u32 i = 0; i < wake_count; ++i) {
                    wake_futex_waiter(wake_list[i].get());
                }
            }
        }
    } // namespace

    void futex_tick() {
        const u64 now = monotonic_now_ns();
        if (now == 0)
            return;

        expire_waiters(now);
    }
} // namespace astia::proc

#if defined(ASTIA_FUTEX_HOST_TEST)
namespace astia::proc::detail {
    futex_test_pre_arm futex_test_pre_arm_hook = nullptr;

    void futex_test_set_pre_arm(futex_test_pre_arm hook) {
        futex_test_pre_arm_hook = hook;
    }

    core::task<i64> futex_test_wait(thread* self, u32* word, u32 expected, u64 address,
                                    u64 deadline, bool cancellation_point) {
        auto waited = co_await futex_wait_locked(
            address, expected, deadline, cancellation_point, false, nullptr, self,
            mm::shptr<process>{}, mm::shptr<thread>::borrowed(self), word, nullptr);

        co_return waited ? waited.value : error_errno(waited.error);
    }

    bool futex_test_park(futex_test_registration& registration, thread* self, i64* result,
                         u64 address, u32 expected, u64 deadline,
                         bool cancellation_point) {
        if (self == nullptr || result == nullptr || !futex_word_aligned(address))
            return false;

        auto& bucket = bucket_for_private(address);

        arch::interrupt_guard gate;
        core::spinlock_guard  lock(bucket.lock);

        if (astia::atomic_ref<u32>(*reinterpret_cast<u32*>(address))
                .load(astia::memory_order::seq_cst) != expected)
            return false;

        if (!reserve_waiter())
            return false;

        futex_waiter value{};

        value.address            = address;
        value.deadline           = deadline;
        value.cancellation_point = cancellation_point;
        value.result             = result;
        value.value              = mm::shptr<thread>::borrowed(self);

        futex_registration published;

        if (!publish_waiter(bucket, static_cast<futex_waiter&&>(value), published)) {
            astia::atomic_ref<u32>(waiter_count)
                .fetch_sub(1, astia::memory_order::acq_rel);

            return false;
        }

        registration = {published.ticket, published.slot, address};

        return true;
    }

    bool futex_test_complete(const futex_test_registration& registration, thread* self) {
        auto& bucket = bucket_for_private(registration.address);

        arch::interrupt_guard gate;
        core::spinlock_guard  lock(bucket.lock);

        return complete_waiter(bucket, {registration.ticket, registration.slot}, self);
    }

    bool futex_test_detach(thread* target) {
        bool deferred = false;

        return detach_waiter(target, -EINTR, false, deferred);
    }

    u32 futex_test_wake(u64 address, u32 count) {
        auto& bucket = bucket_for_private(address);

        arch::interrupt_guard gate;
        mm::shptr<thread>     wake_list[futex_bucket_capacity];

        u32 wake_count = 0;

        {
            core::spinlock_guard lock(bucket.lock);

            for (u32 i = 0; i < futex_bucket_capacity && wake_count < count; ++i) {
                auto& waiter = bucket.waiters[i];

                if (!waiter.value || waiter.shared || waiter.address != address)
                    continue;

                wake_list[wake_count++] = waiter.value;

                waiter.release_shared_mapping();

                waiter = {};

                astia::atomic_ref<u32>(waiter_count)
                    .fetch_sub(1, astia::memory_order::acq_rel);
            }
        }

        for (u32 i = 0; i < wake_count; ++i) {
            wake_futex_waiter(wake_list[i].get());
        }

        return wake_count;
    }

    void futex_test_expire(u64 now) {
        expire_waiters(now);
    }

    void futex_test_reset() {
        futex_test_pre_arm_hook = nullptr;

        arch::interrupt_guard gate;

        for (auto& bucket : buckets()) {
            core::spinlock_guard lock(bucket.lock);

            for (auto& waiter : bucket.waiters) {
                waiter.release_shared_mapping();

                waiter = {};
            }
        }

        astia::atomic_ref<u32>(waiter_count).store(0, astia::memory_order::release);
    }

    u32 futex_test_waiter_count() {
        return astia::atomic_ref<u32>(waiter_count).load(astia::memory_order::acquire);
    }
} // namespace astia::proc::detail
#endif
