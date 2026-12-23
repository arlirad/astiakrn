#include <astia/api/errno.h>
#include <astia/api/signal.h>

#include "../../mapping.hpp"
#include "../../proc.hpp"
#include "../signal_send.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    struct sigqueue : sys::syscall_handler<sigqueue, sys::syscall_id::sigqueue,
                                           sys::syscall_mode::sync> {
        static i64 invoke(i32 pid_raw, i32 signal_raw, uintptr_t value) {
            auto mapped_signal = mapper<signal_number>::from(signal_raw);

            if (!mapped_signal || !valid_signal(mapped_signal.value))
                return -EINVAL;

            auto* caller = current_process();
            if (caller == nullptr)
                return -ESRCH;

            signal_info info{};

            info.code  = ASTIA_SI_QUEUE;
            info.pid   = static_cast<i32>(raw_id(caller->pid()));
            info.uid   = caller->uid();
            info.value = value;

            return send_signal_selector(pid_raw, mapped_signal.value, info);
        }
    };
} // namespace astia::proc::syscalls
