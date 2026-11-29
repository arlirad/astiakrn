#include <astia/api/errno.h>
#include <astia/api/syscalls.h>
#include <astia/arch/timer.hpp>
#include <astia/memory.hpp>

#include "../../proc.hpp"
#include "user_mem.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    struct times
        : sys::syscall_handler<times, sys::syscall_id::times, sys::syscall_mode::sync> {
        static i64 invoke(sys::user_ptr<astia_tms> output) {
            cpu_usage usage{};

            if (!current_cpu_usage(usage))
                return -ESRCH;

            const u32 hz = arch::timer_hz();
            if (hz == 0)
                return -EIO;

            astia_tms value;

            fill_zero(&value, sizeof value);

            value.elapsed_ticks = arch::timer_ticks();
            value.utime_ticks   = usage.user_ticks;
            value.stime_ticks   = usage.system_ticks;
            value.tick_hz       = hz;

            if (output.null())
                return 0;

            const auto validated = output.validate();

            if (!validated || !sys::copy_out(validated.value.bytes(), &value))
                return -EFAULT;

            return 0;
        }
    };
} // namespace astia::proc::syscalls
