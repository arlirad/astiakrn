#include <astia/api/errno.h>

#include "../../proc.hpp"
#include "user_mem.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    struct chroot : sys::syscall_handler<chroot, sys::syscall_id::chroot,
                                         sys::syscall_mode::async> {
        static core::task<i64> invoke(sys::user_ptr<char> path) {
            auto* owner = current_process();
            if (owner == nullptr)
                co_return -ESRCH;

            char copy[fs::path_max]{};

            if (!sys::copy_in_string(span<char>(copy, sizeof copy), path))
                co_return -EFAULT;

            auto result = co_await owner->chroot(copy);

            co_return result ? result.value : static_cast<i64>(error_errno(result.error));
        }
    };
} // namespace astia::proc::syscalls
