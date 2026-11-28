#pragma once

#include <astia/common.hpp>
#include <astia/mm/shptr.hpp>
#include <astia/resource_limits.hpp>

namespace astia::proc {
    class thread;

    inline constexpr u32 signal_waiter_capacity = resource_limits::queue::signal_waiters;

    /// Identity of one registration.  Tickets are unique within a registry,
    /// so a slot reused by a later registration never matches an older token.
    struct signal_waiter_registration {
        u32 slot   = signal_waiter_capacity;
        u64 ticket = 0;

        bool valid() const {
            return ticket != 0 && slot < signal_waiter_capacity;
        }
    };

    /// A wake request extracted under the registry lock.  The retained
    /// reference keeps the thread (and its coroutine frame) alive after the
    /// lock is dropped, even if the waiter tears itself down in between.
    /// `registration` is re-validated before the wake reaches the scheduler.
    struct signal_wake {
        signal_waiter_registration registration;
        mm::shptr<thread>          value;
    };

    /// Signal waiters are held by reference so the wake path can dereference
    /// a thread after dropping the wait-list lock.  The process's thread
    /// table is the primary owner; a waiter that detaches, exits, and is
    /// reclaimed simply drops to this reference instead of leaving a dangling
    /// raw pointer in the list.  A ticket distinguishes registrations that
    /// reuse the same slot.
    class signal_waiter_registry {
        public:
        bool add(const mm::shptr<thread>& value, bool timed = false, u64 deadline = 0) {
            if (!value)
                return false;

            for (u32 i = 0; i < signal_waiter_capacity; ++i) {
                if (_values[i].value && _values[i].value.get() == value.get())
                    return true;
            }

            for (u32 i = 0; i < signal_waiter_capacity; ++i) {
                if (!_values[i].value) {
                    auto& waiter = _values[i];

                    waiter.value        = value;
                    waiter.ticket       = ++_next_ticket;
                    waiter.timed        = timed;
                    waiter.deadline     = deadline;
                    waiter.expired      = false;
                    waiter.wake_pending = false;

                    return true;
                }
            }

            return false;
        }

        /// Move every matching entry to `output` so the caller can drop the
        /// references after releasing the registry lock.
        u32 remove(thread* value, mm::shptr<thread>* output, u32 capacity) {
            if (output == nullptr || value == nullptr)
                return 0;

            u32 count = 0;

            for (u32 i = 0; i < signal_waiter_capacity; ++i) {
                auto& waiter = _values[i];

                if (!waiter.value || waiter.value.get() != value)
                    continue;

                if (count == capacity)
                    break;

                output[count++] = static_cast<mm::shptr<thread>&&>(waiter.value);
                waiter          = {};
            }

            return count;
        }

        u32 snapshot(signal_wake* output, u32 capacity) const {
            if (output == nullptr)
                return 0;

            u32 count = 0;

            for (u32 i = 0; i < signal_waiter_capacity && count < capacity; ++i) {
                const auto& waiter = _values[i];

                if (!waiter.value)
                    continue;

                output[count].registration = {i, waiter.ticket};
                output[count].value        = waiter.value;

                ++count;
            }

            return count;
        }

        bool timed_out(thread* value) const {
            for (u32 i = 0; i < signal_waiter_capacity; ++i) {
                if (_values[i].value && _values[i].value.get() == value)
                    return _values[i].expired;
            }

            return false;
        }

        bool consume_wake(thread* value) {
            for (u32 i = 0; i < signal_waiter_capacity; ++i) {
                auto& waiter = _values[i];

                if (!waiter.value || waiter.value.get() != value)
                    continue;

                const bool pending = waiter.wake_pending;

                waiter.wake_pending = false;

                return pending;
            }

            return false;
        }

        u32 wake(signal_wake* output, u32 capacity) {
            if (output == nullptr)
                return 0;

            u32 count = 0;

            for (u32 i = 0; i < signal_waiter_capacity && count < capacity; ++i) {
                auto& waiter = _values[i];

                if (!waiter.value)
                    continue;

                waiter.wake_pending        = true;
                output[count].registration = {i, waiter.ticket};
                output[count].value        = waiter.value;

                ++count;
            }

            return count;
        }

        u32 expire(u64 now, signal_wake* output, u32 capacity) {
            if (output == nullptr)
                return 0;

            u32 count = 0;

            for (u32 i = 0; i < signal_waiter_capacity && count < capacity; ++i) {
                auto& waiter = _values[i];

                if (!waiter.value || !waiter.timed || waiter.expired ||
                    waiter.deadline > now)
                    continue;

                waiter.expired             = true;
                waiter.wake_pending        = true;
                output[count].registration = {i, waiter.ticket};
                output[count].value        = waiter.value;

                ++count;
            }

            return count;
        }

        /// Whether `registration` still names the entry holding `value`.
        /// A removed or reused slot reports false so the wake is treated as
        /// already delivered instead of touching the new occupant.
        bool registration_current(const signal_waiter_registration& registration,
                                  const thread*                     value) const {
            if (!registration.valid() || value == nullptr)
                return false;

            const auto& waiter = _values[registration.slot];

            return waiter.value && waiter.value.get() == value &&
                   waiter.ticket == registration.ticket;
        }

        private:
        struct waiter {
            mm::shptr<thread> value;
            u64               ticket       = 0;
            bool              timed        = false;
            u64               deadline     = 0;
            bool              expired      = false;
            bool              wake_pending = false;
        };

        waiter _values[signal_waiter_capacity]{};
        u64    _next_ticket = 0;
    };
} // namespace astia::proc
