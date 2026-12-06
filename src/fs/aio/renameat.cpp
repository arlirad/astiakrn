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
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               renameat_view view, [[maybe_unused]] core::cltoken token) noexcept {
            char old_path[fs::path_max], new_path[fs::path_max];

            long old_copy_rc =
                copy_user_string(old_path, sizeof old_path, view.oldpath());
            if (old_copy_rc < 0)
                co_return static_cast<i32>(old_copy_rc);

            long new_copy_rc =
                copy_user_string(new_path, sizeof new_path, view.newpath());
            if (new_copy_rc < 0)
                co_return static_cast<i32>(new_copy_rc);

            auto* current = proc::current_process();

            char old_resolved[fs::path_max], new_resolved[fs::path_max];

            if (current == nullptr)
                co_return -ESRCH;

            long old_rc = resolve_at_sync(current, view.olddirfd(), old_path,
                                          old_resolved, sizeof old_resolved, false);
            i32  new_dirfd =
                view.newdirfd() == 0 ? AT_FDCWD : static_cast<i32>(view.newdirfd());
            long new_rc = resolve_at_sync(current, new_dirfd, new_path, new_resolved,
                                          sizeof new_resolved, false);

            if (old_rc < 0)
                co_return (i32) old_rc;

            if (new_rc < 0)
                co_return (i32) new_rc;

            // The identity is captured once, from the resolution the checks
            // below use.  The rename must move this same node; a source name
            // that changed after the checks fails with -EAGAIN.
            const fs::node_identity checked = fs::node_identity_of_sync(old_resolved);

            if (!parent_writable_sync(current, old_resolved) ||
                !parent_writable_sync(current, new_resolved))
                co_return -EACCES;

            if (!sticky_directory_allows_sync(current, old_resolved) ||
                !sticky_directory_allows_sync(current, new_resolved))
                co_return -EPERM;

            fs::events::rename_checked::emit(old_resolved);

            co_return static_cast<i32>(
                fs::rename_path_verified(old_resolved, new_resolved, checked));
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor renameat_descriptor = renameat::descriptor;
} // namespace astia::io::aio::operations
