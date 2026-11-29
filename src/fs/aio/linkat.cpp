#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct linkat : handler<linkat, opcode::linkat> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               astia_sqe sqe, [[maybe_unused]] core::cltoken token) noexcept {
            char old_path[fs::path_max], new_path[fs::path_max];

            if ((sqe.op_flags & ~static_cast<u32>(AT_SYMLINK_FOLLOW)) != 0)
                co_return -EINVAL;

            const bool follow_old = (sqe.op_flags & AT_SYMLINK_FOLLOW) != 0;

            long old_copy_rc = copy_user_string(old_path, sizeof old_path,
                                                memory::user_ptr<char>(sqe.address));
            if (old_copy_rc < 0)
                co_return static_cast<i32>(old_copy_rc);

            long new_copy_rc = copy_user_string(new_path, sizeof new_path,
                                                memory::user_ptr<char>(sqe.offset));
            if (new_copy_rc < 0)
                co_return static_cast<i32>(new_copy_rc);

            auto* current = proc::current_process();
            if (current == nullptr)
                co_return -ESRCH;

            char old_resolved[fs::path_max], new_resolved[fs::path_max];
            long old_rc    = resolve_at(current, sqe.fd, old_path, old_resolved,
                                        sizeof old_resolved, follow_old);
            i32  new_dirfd = sqe.length == 0 ? AT_FDCWD : static_cast<i32>(sqe.length);
            long new_rc    = resolve_at(current, new_dirfd, new_path, new_resolved,
                                        sizeof new_resolved, false);

            if (old_rc < 0)
                co_return (i32) old_rc;

            if (new_rc < 0)
                co_return (i32) new_rc;

            if (!parent_searchable(current, old_resolved) ||
                !parent_writable(current, new_resolved))
                co_return -EACCES;

            co_return static_cast<i32>(
                fs::link_path(old_resolved, new_resolved, follow_old));
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor linkat_descriptor = linkat::descriptor;
} // namespace astia::io::aio::operations
