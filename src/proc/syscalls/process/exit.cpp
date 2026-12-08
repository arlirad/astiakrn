#include <astia/api/errno.h>
#include <astia/log.hpp>

using logs = astia::log::context<"proc">;

#include "../../proc.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    struct exit
        : sys::syscall_handler<exit, sys::syscall_id::exit, sys::syscall_mode::sync> {
        static i64 invoke(i64 status) {
            auto* thread = current_thread();
            if (thread == nullptr)
                return -ESRCH;

            logs::info("user thread exit pid=%d tid=%d status=%ld",
                       thread->owner() ? static_cast<int>(raw_id(thread->owner()->pid()))
                                       : -1,
                       static_cast<int>(thread->tid()), status);

            if (thread->owner() != nullptr)
                thread->owner()->request_exit(thread, static_cast<i32>(status));

            thread->exit(reinterpret_cast<void*>(static_cast<usz>(status)));
            __builtin_unreachable();
        }
    };
} // namespace astia::proc::syscalls
