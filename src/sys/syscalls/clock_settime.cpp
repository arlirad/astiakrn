#include <astia/api/errno.h>
#include <astia/api/syscalls.h>
#include <astia/arch/entropy.hpp>
#include <astia/memory.hpp>

#include "../../proc/proc.hpp"
#include "../time.hpp"
#include "user_mem.hpp"

#include <syscall.hpp>

namespace astia::sys::syscalls {
    struct clock_settime
        : sys::syscall_handler<clock_settime, sys::syscall_id::clock_settime,
                               sys::syscall_mode::sync> {
        static i64 invoke(i32 clock_id, sys::user_ptr<astia_timespec> value_ptr) {
            if (clock_id != CLOCK_REALTIME)
                return -EINVAL;

            if (value_ptr.null())
                return -EINVAL;

            const auto range = value_ptr.validate();

            astia_timespec value{};

            if (!range || !sys::copy_in(&value, range.value.bytes()))
                return -EFAULT;

            if (value.tv_sec < 0 || value.tv_nsec < 0 ||
                value.tv_nsec >= static_cast<i64>(nanoseconds_per_second))
                return -EINVAL;

            auto* current = proc::current_process();
            if (current == nullptr)
                return -ESRCH;

            if (current->euid() != 0)
                return -EPERM;

            set_realtime_epoch(value.tv_sec);

            // Persist it in the platform wall clock so the next boot agrees.
            (void) arch::set_wall_clock(static_cast<u64>(value.tv_sec));

            return 0;
        }
    };
} // namespace astia::sys::syscalls
