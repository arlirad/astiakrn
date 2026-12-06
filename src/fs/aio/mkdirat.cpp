#include "../../io/aio/handler.hpp"
#include "../events.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct mkdirat_view : op_view {
        using op_view::op_view;

        int32_t dirfd() const {
            return fd();
        }

        memory::user_ptr<char> path() const {
            return memory::user_ptr<char>(address());
        }

        u32 mode() const {
            return aux();
        }
    };

    struct mkdirat : handler<mkdirat, opcode::mkdirat, mkdirat_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               mkdirat_view view, [[maybe_unused]] core::cltoken token) noexcept {
            char path[fs::path_max];

            long copy_rc = copy_user_string(path, sizeof path, view.path());
            if (copy_rc < 0)
                co_return static_cast<i32>(copy_rc);

            usz length = 0;

            while (path[length] != '\0') {
                ++length;
            }

            while (length > 1 && path[length - 1] == '/') {
                path[--length] = '\0';
            }

            auto* current = proc::current_process();

            char resolved[fs::path_max];

            if (current == nullptr)
                co_return -ESRCH;

            long resolve_rc = resolve_at_sync(current, view.dirfd(), path, resolved,
                                              sizeof resolved, false);
            if (resolve_rc < 0)
                co_return (i32) resolve_rc;

            if (fs::node_type_sync(resolved) == fs::directory_lnk)
                co_return -EEXIST;

            if (!parent_writable(current, resolved))
                co_return -EACCES;

            const auto requested = mapper<fs::file_mode>::from(view.mode());

            if (!requested.has_value)
                co_return -EINVAL;

            // Ownership is part of the creation itself.  A pathname chown
            // afterwards would resolve the name a second time and could follow
            // a replacement symlink, handing an arbitrary file to the caller.
            const fs::creation_attributes attributes{
                fs::apply_umask(requested.value, current->umask()).permissions(),
                uid_t{current->euid()}, gid_t{current->egid()}};

            fs::events::mkdir_checked::emit(resolved);

            co_return static_cast<i32>(fs::make_directory(resolved, attributes));
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor mkdirat_descriptor = mkdirat::descriptor;
} // namespace astia::io::aio::operations
