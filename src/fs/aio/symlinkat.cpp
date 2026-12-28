#include "../../io/aio/handler.hpp"
#include "../events.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct symlinkat_view : op_view {
        using op_view::op_view;

        int32_t dirfd() const {
            return fd();
        }

        memory::user_ptr<char> target() const {
            return memory::user_ptr<char>(address());
        }

        memory::user_ptr<char> path() const {
            return memory::user_ptr<char>(offset());
        }
    };

    struct symlinkat : handler<symlinkat, opcode::symlinkat, symlinkat_view> {
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             symlinkat_view                    view,
                                             core::cltoken token) noexcept {
            auto* const current = owner_of(slot);
            if (current == nullptr)
                co_return -ESRCH;

            char target[fs::path_max], path[fs::path_max];

            long target_rc =
                copy_user_string(current, target, sizeof target, view.target());
            if (target_rc < 0)
                co_return static_cast<i32>(target_rc);

            long path_rc = copy_user_string(current, path, sizeof path, view.path());
            if (path_rc < 0)
                co_return static_cast<i32>(path_rc);

            char resolved[fs::path_max];


            auto resolved_result = co_await resolve_at(current, view.dirfd(), path,
                                                       resolved, sizeof resolved, false);

            const long resolve_rc =
                resolved_result ? resolved_result.value
                                : static_cast<long>(error_errno(resolved_result.error));
            if (resolve_rc < 0)
                co_return (i32) resolve_rc;

            auto writable = co_await parent_writable(current, resolved);

            if (!writable || !writable.value)
                co_return -EACCES;

            // Ownership is part of the link's creation.  A pathname chown
            // afterwards would resolve the name a second time and could follow
            // a replacement, handing an arbitrary object to the caller.  A
            // symlink carries its own owner (lchown semantics) and its mode is
            // the fixed symlink default, since umask never applies to links.
            const fs::creation_attributes attributes{fs::default_symlink_permissions,
                                                     uid_t{current->euid()},
                                                     gid_t{current->egid()}};

            fs::events::symlink_checked::emit(resolved);

            auto result = co_await fs::make_symlink(target, resolved, attributes, token);

            co_return static_cast<i32>(result ? result.value : error_errno(result.error));
        }
    };

    extern const operation_descriptor symlinkat_descriptor = symlinkat::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(symlinkat);
} // namespace astia::io::aio::operations
