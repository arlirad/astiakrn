#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct mkfifo : handler<mkfifo, opcode::mkfifo> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               astia_sqe sqe, [[maybe_unused]] core::cltoken token) noexcept {
            char path[fs::path_max];

            long copy_rc =
                copy_user_string(path, sizeof path, memory::user_ptr<char>(sqe.address));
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

            long resolve_rc =
                resolve_at(current, sqe.fd, path, resolved, sizeof resolved, false);
            if (resolve_rc < 0)
                co_return (i32) resolve_rc;

            if (fs::node_type(resolved) != fs::directory_unknown)
                co_return -EEXIST;

            if (!parent_writable(current, resolved))
                co_return -EACCES;

            const auto requested = mapper<fs::file_mode>::from(sqe.aux);

            if (!requested.has_value || !requested.value.is_fifo())
                co_return -EINVAL;

            const long rc = fs::make_fifo(
                resolved, fs::apply_umask(requested.value, current->umask()));
            if (rc >= 0)
                (void) fs::chown_path(resolved, uid_t{current->euid()},
                                      gid_t{current->egid()});

            co_return static_cast<i32>(rc);
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor mkfifo_descriptor = mkfifo::descriptor;
} // namespace astia::io::aio::operations
