#include <astia/api/errno.h>
#include <astia/fs/filesystem.hpp>

#include "../../proc/proc.hpp"
#include "../../sys/user_mem.hpp"

#include <syscall.hpp>

namespace astia::fs::syscalls {
    struct mount
        : sys::syscall_handler<mount, sys::syscall_id::mount, sys::syscall_mode::async> {
        static core::task<i64> invoke(sys::user_ptr<char> type_address,
                                      sys::user_ptr<char> target_address,
                                      sys::user_ptr<char> source_address) {
            char type[path_max]{};
            char target[path_max]{};
            char source[path_max]{};

            if (!sys::copy_in_string(span<char>(type, sizeof type), type_address) ||
                !sys::copy_in_string(span<char>(target, sizeof target), target_address))
                co_return -EFAULT;

            if (!source_address.null() &&
                !sys::copy_in_string(span<char>(source, sizeof source), source_address))
                co_return -EFAULT;

            auto* current = proc::current_process();
            if (current == nullptr)
                co_return -ESRCH;

            if (current->euid() != 0)
                co_return -EPERM;

            char resolved[path_max]{};

            auto resolved_result = co_await current->resolve_path(
                target, span<char>(resolved, sizeof resolved), false);

            const i64 resolve_rc =
                resolved_result ? resolved_result.value
                                : static_cast<i64>(error_errno(resolved_result.error));
            if (resolve_rc < 0)
                co_return resolve_rc;

            auto mounted = co_await mount_type_async(
                type, resolved, source_address.null() ? nullptr : source);

            co_return mounted ? mounted.value
                              : static_cast<i64>(error_errno(mounted.error));
        }
    };
} // namespace astia::fs::syscalls
