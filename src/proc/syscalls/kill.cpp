#include <astia/api/errno.h>
#include <astia/api/signal.h>

#include "../mapping.hpp"
#include "../proc.hpp"
#include "signal_send.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    struct kill
        : sys::syscall_handler<kill, sys::syscall_id::kill, sys::syscall_mode::sync> {
        static i64 invoke(i32 pid_raw, i32 signal_raw) {
            auto mapped_signal = signal_raw == 0
                                     ? optional<signal_number>(signal_number{})
                                     : mapper<signal_number>::from(signal_raw);
            if (!mapped_signal)
                return -EINVAL;

            signal_info info{};

            if (mapped_signal.value != signal_number{}) {
                auto* caller = current_process();
                if (caller == nullptr)
                    return -ESRCH;

                info.code = ASTIA_SI_USER;
                info.pid  = static_cast<i32>(raw_id(caller->pid()));
                info.uid  = caller->uid();
            }

            return send_signal_selector(pid_raw, mapped_signal.value, info);
        }
    };
} // namespace astia::proc::syscalls
