#include "../../io/aio/handler.hpp"
#include "../events.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct renameat_view : op_view {
        using op_view::op_view;

        int32_t olddirfd() const {
            return fd();
        }

        memory::user_ptr<char> newpath() const {
            return memory::user_ptr<char>(offset());
        }

        memory::user_ptr<char> oldpath() const {
            return memory::user_ptr<char>(address());
        }

        u32 newdirfd() const {
            return length();
        }
    };

    struct renameat : handler<renameat, opcode::renameat, renameat_view> {
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             renameat_view                     view,
                                             core::cltoken token) noexcept {
            auto* const current = owner_of(slot);
            if (current == nullptr)
                co_return -ESRCH;

            char old_path[fs::path_max], new_path[fs::path_max];

            long old_copy_rc =
                copy_user_string(current, old_path, sizeof old_path, view.oldpath());
            if (old_copy_rc < 0)
                co_return static_cast<i32>(old_copy_rc);

            long new_copy_rc =
                copy_user_string(current, new_path, sizeof new_path, view.newpath());
            if (new_copy_rc < 0)
                co_return static_cast<i32>(new_copy_rc);

            char old_resolved[fs::path_max], new_resolved[fs::path_max];

            auto old_result =
                co_await resolve_at(current, view.olddirfd(), old_path, old_resolved,
                                    sizeof old_resolved, false);

            i32 new_dirfd =
                view.newdirfd() == 0 ? AT_FDCWD : static_cast<i32>(view.newdirfd());

            auto new_result = co_await resolve_at(
                current, new_dirfd, new_path, new_resolved, sizeof new_resolved, false);

            const long old_rc = old_result
                                    ? old_result.value
                                    : static_cast<long>(error_errno(old_result.error));
            const long new_rc = new_result
                                    ? new_result.value
                                    : static_cast<long>(error_errno(new_result.error));

            if (old_rc < 0)
                co_return (i32) old_rc;

            if (new_rc < 0)
                co_return (i32) new_rc;

            // The identity is captured once, from the resolution the checks
            // below use.  The rename must move this same node; a source name
            // that changed after the checks fails with -EAGAIN.
            auto checked_result = co_await fs::node_identity_of(old_resolved);

            const fs::node_identity checked =
                checked_result ? checked_result.value : fs::node_identity{};

            auto old_writable = co_await parent_writable(current, old_resolved);
            auto new_writable = co_await parent_writable(current, new_resolved);

            if (!old_writable || !old_writable.value || !new_writable ||
                !new_writable.value)
                co_return -EACCES;

            auto old_sticky = co_await sticky_directory_allows(current, old_resolved);
            auto new_sticky = co_await sticky_directory_allows(current, new_resolved);

            if (!old_sticky || !old_sticky.value || !new_sticky || !new_sticky.value)
                co_return -EPERM;

            fs::events::rename_checked::emit(old_resolved);

            auto result = co_await fs::rename_path_verified(old_resolved, new_resolved,
                                                            checked, token);

            co_return static_cast<i32>(result ? result.value : error_errno(result.error));
        }
    };

    extern const operation_descriptor renameat_descriptor = renameat::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(renameat);
} // namespace astia::io::aio::operations
