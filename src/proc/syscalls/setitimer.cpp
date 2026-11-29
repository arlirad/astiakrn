#include <astia/api/errno.h>
#include <astia/api/syscalls.h>
#include <astia/arch/timer.hpp>

#include "../proc.hpp"
#include "itimer_common.hpp"
#include "syscall.hpp"
#include "user_mem.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    struct setitimer : sys::syscall_handler<setitimer, sys::syscall_id::setitimer,
                                            sys::syscall_mode::sync> {
        static i64 invoke(i32 which, sys::user_ptr<astia_itimerval> value_ptr,
                          sys::user_ptr<astia_itimerval> old_ptr) {
            if (which != ASTIA_ITIMER_REAL || value_ptr.null())
                return -EINVAL;

            const auto value_range = value_ptr.validate();

            astia_itimerval value{};

            if (!value_range || !sys::copy_in(&value, value_range.value.bytes()))
                return -EFAULT;

            if (!itimer_detail::valid_timeval(value.it_interval) ||
                !itimer_detail::valid_timeval(value.it_value))
                return -EINVAL;

            if (!old_ptr.null() && !old_ptr.validate())
                return -EFAULT;

            auto* owner = current_process();
            if (owner == nullptr)
                return -ESRCH;

            const u32 hz = arch::timer_hz();
            if (hz == 0)
                return -EIO;

            u64 value_ticks    = 0;
            u64 interval_ticks = 0;

            if (!itimer_detail::timeval_to_ticks(value.it_value, hz, value_ticks) ||
                !itimer_detail::timeval_to_ticks(value.it_interval, hz, interval_ticks))
                return -EINVAL;

            const u64 now = arch::timer_ticks();

            const process::real_timer_state old =
                owner->set_real_timer(value_ticks, interval_ticks, now);

            if (!old_ptr.null()) {
                const astia_itimerval output = itimer_detail::to_itimerval(old, now, hz);
                const auto            old_range = old_ptr.validate();

                if (!old_range || !sys::copy_out(old_range.value.bytes(), &output))
                    return -EFAULT;
            }

            return 0;
        }
    };
} // namespace astia::proc::syscalls
