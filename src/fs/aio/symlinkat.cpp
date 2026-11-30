#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct symlinkat : handler<symlinkat, opcode::symlinkat> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               astia_sqe sqe, [[maybe_unused]] core::cltoken token) noexcept {
            char target[fs::path_max], path[fs::path_max];

            long target_rc = copy_user_string(target, sizeof target,
                                              memory::user_ptr<char>(sqe.address));
            if (target_rc < 0)
                co_return static_cast<i32>(target_rc);

            long path_rc =
                copy_user_string(path, sizeof path, memory::user_ptr<char>(sqe.offset));
            if (path_rc < 0)
                co_return static_cast<i32>(path_rc);

            auto* current = proc::current_process();

            char resolved[fs::path_max];

            if (!current)
                co_return -ESRCH;

            long resolve_rc =
                resolve_at(current, sqe.fd, path, resolved, sizeof resolved, false);
            if (resolve_rc < 0)
                co_return (i32) resolve_rc;

            if (!parent_writable(current, resolved))
                co_return -EACCES;

            long link_rc = fs::make_symlink(target, resolved);
            if (link_rc >= 0)
                (void) fs::chown_path(resolved, uid_t{current->euid()},
                                      gid_t{current->egid()}, false);

            co_return (i32) link_rc;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor symlinkat_descriptor = symlinkat::descriptor;
} // namespace astia::io::aio::operations
