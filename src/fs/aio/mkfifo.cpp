#include "../../io/aio/handler.hpp"
#include "../events.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct mkfifo_view : op_view {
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

    struct mkfifo : handler<mkfifo, opcode::mkfifo, mkfifo_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               mkfifo_view view, [[maybe_unused]] core::cltoken token) noexcept {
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
            if (current == nullptr)
                co_return -ESRCH;

            char resolved[fs::path_max];

            long resolve_rc = resolve_at_sync(current, view.dirfd(), path, resolved,
                                              sizeof resolved, false);
            if (resolve_rc < 0)
                co_return (i32) resolve_rc;

            if (fs::node_type_sync(resolved) != fs::directory_unknown)
                co_return -EEXIST;

            if (!parent_writable(current, resolved))
                co_return -EACCES;

            const auto requested = mapper<fs::file_mode>::from(view.mode());

            if (!requested.has_value || !requested.value.is_fifo())
                co_return -EINVAL;

            // Ownership is assigned while the FIFO is still unpublished.  No
            // pathname chown follows, so a replacement name is never chowned.
            const fs::creation_attributes attributes{
                fs::apply_umask(requested.value, current->umask()).permissions(),
                uid_t{current->euid()}, gid_t{current->egid()}};

            fs::events::mkfifo_checked::emit(resolved);

            co_return static_cast<i32>(fs::make_fifo(resolved, attributes));
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor mkfifo_descriptor = mkfifo::descriptor;
} // namespace astia::io::aio::operations
