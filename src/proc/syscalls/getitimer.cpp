#include <astia/api/errno.h>
#include <astia/api/syscalls.h>
#include <astia/arch/timer.hpp>

#include "../proc.hpp"
#include "itimer_common.hpp"
#include "syscall.hpp"
#include "user_mem.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    struct getitimer : sys::syscall_handler<getitimer, sys::syscall_id::getitimer,
                                            sys::syscall_mode::sync> {
        static i64 invoke(i32 which, sys::user_ptr<astia_itimerval> value_ptr) {
            if (which != ASTIA_ITIMER_REAL || value_ptr.null())
                return -EINVAL;

            const auto value_range = value_ptr.validate();
            if (!value_range)
                return -EFAULT;

            auto* owner = current_process();
            if (owner == nullptr)
                return -ESRCH;

            const u32 hz = arch::timer_hz();
            if (hz == 0)
                return -EIO;

            const astia_itimerval output =
                itimer_detail::to_itimerval(owner->real_timer(), arch::timer_ticks(), hz);

            if (!sys::copy_out(value_range.value.bytes(), &output))
                return -EFAULT;

            return 0;
        }
    };
} // namespace astia::proc::syscalls
