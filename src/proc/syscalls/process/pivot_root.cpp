#include <astia/api/errno.h>
#include <astia/fs/filesystem.hpp>

#include "../../proc.hpp"
#include "user_mem.hpp"

#include <syscall.hpp>

namespace astia::proc::syscalls {
    struct pivot_root : sys::syscall_handler<pivot_root, sys::syscall_id::pivot_root,
                                             sys::syscall_mode::async> {
        static core::task<i64> invoke(sys::user_ptr<char> new_root_address,
                                      sys::user_ptr<char> put_old_address) {
            char new_root[fs::path_max]{};
            char put_old[fs::path_max]{};

            if (!sys::copy_in_string(span<char>(new_root, sizeof new_root),
                                     new_root_address) ||
                !sys::copy_in_string(span<char>(put_old, sizeof put_old),
                                     put_old_address))
                co_return -EFAULT;

            auto* owner = current_process();
            if (owner == nullptr)
                co_return -ESRCH;

            if (owner->euid() != 0)
                co_return -EPERM;

            char new_canonical[fs::path_max]{};
            char put_canonical[fs::path_max]{};

            auto new_resolved = co_await owner->resolve_path(
                new_root, span<char>(new_canonical, sizeof new_canonical), true);

            i64 rc = new_resolved ? new_resolved.value
                                  : static_cast<i64>(error_errno(new_resolved.error));
            if (rc < 0)
                co_return rc;

            auto put_resolved = co_await owner->resolve_path(
                put_old, span<char>(put_canonical, sizeof put_canonical), true);

            rc = put_resolved ? put_resolved.value
                              : static_cast<i64>(error_errno(put_resolved.error));
            if (rc < 0)
                co_return rc;

            char root[fs::path_max]{};

            if (owner->copy_root(root, sizeof root) != 0 || root[0] != '/' ||
                root[1] != '\0')
                co_return -EINVAL;

            rc = fs::pivot_root_type(new_canonical, put_canonical);
            if (rc < 0)
                co_return rc;

            // The process root stays "/", which now names the new root; the
            // working directory follows so no stale path is left behind.
            auto moved = co_await owner->change_directory("/");

            co_return moved ? moved.value : -error_errno(moved.error);
        }
    };
} // namespace astia::proc::syscalls
