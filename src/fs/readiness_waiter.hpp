#pragma once

#include <astia/common.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/mm/share.hpp>

#include "../proc/thread.hpp"

// Readiness waiters: threads parked until a file (or another source) becomes
// ready.  Shared by the epoll wait path and, later, the AIO poll operation -
// both register a waiter, are woken by the device-ready hook, and consume the
// wake when they resume.
namespace astia::fs {
    inline constexpr u32 readiness_waiter_slots = 32;

    struct waiter_registration {
        u32 slot   = readiness_waiter_slots;
        u64 ticket = 0;

        bool valid() const {
            return ticket != 0 && slot < readiness_waiter_slots;
        }
    };

    struct waiter_wake {
        waiter_registration     registration;
        mm::shptr<proc::thread> value;
    };

    struct waiter_entry {
        mm::shptr<proc::thread> value;
        u64                     ticket       = 0;
        u64                     deadline     = 0;
        bool                    timed        = false;
        bool                    expired      = false;
        bool                    wake_pending = false;
    };

    class readiness_waiter_registry {
        public:
        bool add(const mm::shptr<proc::thread>& value, bool timed, u64 deadline) {
            if (!value)
                return false;

            for (u32 index = 0; index < readiness_waiter_slots; ++index) {
                if (_entries[index].value && _entries[index].value.get() == value.get())
                    return true;
            }

            for (u32 index = 0; index < readiness_waiter_slots; ++index) {
                waiter_entry& entry = _entries[index];

                if (entry.value)
                    continue;

                entry.value        = value;
                entry.ticket       = ++_next_ticket;
                entry.deadline     = deadline;
                entry.timed        = timed;
                entry.expired      = false;
                entry.wake_pending = false;

                return true;
            }

            return false;
        }

        u32 remove(proc::thread* value, mm::shptr<proc::thread>* output, u32 capacity) {
            if (value == nullptr || output == nullptr)
                return 0;

            u32 count = 0;

            for (u32 index = 0; index < readiness_waiter_slots; ++index) {
                waiter_entry& entry = _entries[index];

                if (!entry.value || entry.value.get() != value)
                    continue;

                if (count == capacity)
                    break;

                output[count++] = static_cast<mm::shptr<proc::thread>&&>(entry.value);
                entry           = {};
            }

            return count;
        }

        bool consume_wake(proc::thread* value) {
            for (u32 index = 0; index < readiness_waiter_slots; ++index) {
                waiter_entry& entry = _entries[index];

                if (!entry.value || entry.value.get() != value)
                    continue;

                const bool pending = entry.wake_pending;

                entry.wake_pending = false;

                return pending;
            }

            return false;
        }

        bool timed_out(proc::thread* value) const {
            for (u32 index = 0; index < readiness_waiter_slots; ++index) {
                const waiter_entry& entry = _entries[index];

                if (entry.value && entry.value.get() == value)
                    return entry.expired;
            }

            return false;
        }

        u32 wake(waiter_wake* output, u32 capacity) {
            if (output == nullptr)
                return 0;

            u32 count = 0;

            for (u32 index = 0; index < readiness_waiter_slots && count < capacity;
                 ++index) {
                waiter_entry& entry = _entries[index];

                if (!entry.value)
                    continue;

                entry.wake_pending         = true;
                output[count].registration = {index, entry.ticket};
                output[count].value        = entry.value;

                ++count;
            }

            return count;
        }

        u32 expire(u64 now_ticks, waiter_wake* output, u32 capacity) {
            if (output == nullptr)
                return 0;

            u32 count = 0;

            for (u32 index = 0; index < readiness_waiter_slots && count < capacity;
                 ++index) {
                waiter_entry& entry = _entries[index];

                if (!entry.value || !entry.timed || entry.expired ||
                    entry.deadline > now_ticks)
                    continue;

                entry.expired              = true;
                entry.wake_pending         = true;
                output[count].registration = {index, entry.ticket};
                output[count].value        = entry.value;

                ++count;
            }

            return count;
        }

        bool registration_current(const waiter_registration& registration,
                                  const proc::thread*        value) const {
            if (!registration.valid() || value == nullptr)
                return false;

            const waiter_entry& entry = _entries[registration.slot];

            return entry.value && entry.value.get() == value &&
                   entry.ticket == registration.ticket;
        }

        private:
        waiter_entry _entries[readiness_waiter_slots]{};
        u64          _next_ticket = 0;
    };

    /// The process-wide table; callers hold readiness_waiter_lock().
    readiness_waiter_registry& readiness_waiters();
    core::spinlock&            readiness_waiter_lock();
} // namespace astia::fs
