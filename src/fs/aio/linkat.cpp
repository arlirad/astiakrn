#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct linkat_view : op_view {
        using op_view::op_view;

        int32_t olddirfd() const {
            return fd();
        }

        u32 link_flags() const {
            return op_flags();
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

    struct linkat : handler<linkat, opcode::linkat, linkat_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               linkat_view view, [[maybe_unused]] core::cltoken token) noexcept {
            char old_path[fs::path_max], new_path[fs::path_max];

            if ((view.link_flags() & ~static_cast<u32>(AT_SYMLINK_FOLLOW)) != 0)
                co_return -EINVAL;

            const bool follow_old = (view.link_flags() & AT_SYMLINK_FOLLOW) != 0;

            long old_copy_rc =
                copy_user_string(old_path, sizeof old_path, view.oldpath());
            if (old_copy_rc < 0)
                co_return static_cast<i32>(old_copy_rc);

            long new_copy_rc =
                copy_user_string(new_path, sizeof new_path, view.newpath());
            if (new_copy_rc < 0)
                co_return static_cast<i32>(new_copy_rc);

            auto* current = proc::current_process();
            if (current == nullptr)
                co_return -ESRCH;

            char old_resolved[fs::path_max], new_resolved[fs::path_max];
            long old_rc = resolve_at_sync(current, view.olddirfd(), old_path,
                                          old_resolved, sizeof old_resolved, follow_old);
            i32  new_dirfd =
                view.newdirfd() == 0 ? AT_FDCWD : static_cast<i32>(view.newdirfd());
            long new_rc = resolve_at_sync(current, new_dirfd, new_path, new_resolved,
                                          sizeof new_resolved, false);

            if (old_rc < 0)
                co_return (i32) old_rc;

            if (new_rc < 0)
                co_return (i32) new_rc;

            if (!parent_searchable_sync(current, old_resolved) ||
                !parent_writable_sync(current, new_resolved))
                co_return -EACCES;

            co_return static_cast<i32>(
                fs::link_path(old_resolved, new_resolved, follow_old));
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor linkat_descriptor = linkat::descriptor;
} // namespace astia::io::aio::operations
