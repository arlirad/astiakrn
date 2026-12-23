#pragma once

#include <astia/api/errno.h>
#include <astia/api/signal.h>

#include "mapping.hpp"
#include "proc.hpp"

namespace astia::proc::syscalls {
    /// Share kill(2)'s pid selector between kill and sigqueue: a positive
    /// value names one process, 0 the caller's group, -1 every permitted
    /// process, and a value below -1 the named group.
    inline i64 send_signal_selector(i32 pid_raw, signal_number value, signal_info info) {
        auto* caller = current_process();
        if (caller == nullptr)
            return -ESRCH;

        const signal_sender sender{caller->uid(), caller->euid()};

        if (pid_raw <= 0) {
            if (pid_raw == -1)
                return signal_all_processes(value, info, sender, caller->pid());

            pgrp_t group = getpgrp();

            if (pid_raw < 0) {
                auto mapped_group = mapper<pgrp_t>::from(-static_cast<i64>(pid_raw));
                if (!mapped_group)
                    return -EINVAL;

                group = mapped_group.value;
            }

            return signal_process_group(group, value, info, &sender);
        }

        auto mapped_pid = mapper<pid_t>::from(pid_raw);
        if (!mapped_pid)
            return -EINVAL;

        return signal_process(mapped_pid.value, value, info, &sender);
    }
} // namespace astia::proc::syscalls
