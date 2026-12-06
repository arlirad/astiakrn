#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    namespace {
        void fill_node_stat(const fs::node_metadata& info, astia_stat* out) {
            __builtin_memset(out, 0, sizeof *out);

            out->dev   = info.device;
            out->ino   = info.inode;
            out->nlink = info.nlink;
            out->mode  = mapper<fs::file_mode>::to(info.mode);
            out->uid   = static_cast<u32>(info.uid);
            out->gid   = static_cast<u32>(info.gid);

            out->atime_sec  = info.timestamps.atime_sec;
            out->atime_nsec = info.timestamps.atime_nsec;
            out->mtime_sec  = info.timestamps.mtime_sec;
            out->mtime_nsec = info.timestamps.mtime_nsec;
            out->ctime_sec  = info.timestamps.ctime_sec;
            out->ctime_nsec = info.timestamps.ctime_nsec;
        }
    } // namespace

    struct statx_view : op_view {
        using op_view::op_view;

        int32_t fd_or_dirfd() const {
            return fd();
        }

        u32 stat_flags() const {
            return op_flags();
        }

        u64 out() const {
            return offset();
        }

        memory::user_ptr<char> path() const {
            return memory::user_ptr<char>(address());
        }

        u32 size() const {
            return length();
        }
    };

    struct statx : handler<statx, opcode::statx, statx_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               statx_view view, [[maybe_unused]] core::cltoken token) noexcept {
            // Footnote ‡ of <astia/api/aio.h>: address NULL means fd is
            // the stat target (fstat), otherwise address is a pathname
            // resolved relative to the directory fd (or AT_FDCWD).
            const auto out = memory::user_ptr<astia_stat>(view.out()).validate();
            if (!out)
                co_return -EFAULT;

            if (!memory::user_span_writable_ok_for(
                    proc::current_process(),
                    span<u8>::bytes(view.out(), sizeof(astia_stat))))
                co_return -EFAULT;

            if (view.size() != sizeof(astia_stat))
                co_return -EINVAL;

            mm::shptr<fs::open_file> handle;

            char resolved[fs::path_max]{};

            const char* identity_path = nullptr;

            if (view.address() != 0) {
                char path[fs::path_max];

                long copy_rc = copy_user_string(path, sizeof path, view.path());
                if (copy_rc < 0)
                    co_return static_cast<i32>(copy_rc);

                auto* current = proc::current_process();
                if (current == nullptr)
                    co_return -EINVAL;

                auto resolved_rc = co_await resolve_at(
                    current, view.fd_or_dirfd() == -1 ? AT_FDCWD : view.fd_or_dirfd(),
                    path, resolved, sizeof resolved,
                    (view.stat_flags() & STATX_NOFOLLOW) == 0);
                if (!resolved_rc)
                    co_return static_cast<i32>(error_errno(resolved_rc.error));

                if (resolved_rc.value < 0)
                    co_return static_cast<i32>(resolved_rc.value);

                identity_path = resolved;

                fs::node_metadata info{};

                auto info_rc = co_await fs::node_info(resolved, info);

                auto* stat_out = reinterpret_cast<astia_stat*>(out.value.get());

                if (!info_rc || info_rc.value < 0) {
                    // Some implicit directories have no standalone node
                    // record; keep the historical probe through the listing.
                    char child[256]{};

                    fs::file_type child_type = fs::directory_unknown;

                    if (fs::read_directory_sync(resolved, 0, child, sizeof child,
                                                &child_type, nullptr) <= 0)
                        co_return !info_rc ? static_cast<i32>(error_errno(info_rc.error))
                                           : static_cast<i32>(info_rc.value);

                    __builtin_memset(stat_out, 0, sizeof *stat_out);

                    stat_out->dev   = fs::node_device(resolved);
                    stat_out->ino   = fs::node_inode(resolved);
                    stat_out->nlink = 1;
                    stat_out->mode  = mapper<fs::file_mode>::to(fs::node_mode(resolved));
                    stat_out->uid   = static_cast<u32>(fs::node_uid(resolved));
                    stat_out->gid   = static_cast<u32>(fs::node_gid(resolved));

                    const fs::file_timestamps times = fs::node_timestamps(resolved);

                    stat_out->atime_sec  = times.atime_sec;
                    stat_out->atime_nsec = times.atime_nsec;
                    stat_out->mtime_sec  = times.mtime_sec;
                    stat_out->mtime_nsec = times.mtime_nsec;
                    stat_out->ctime_sec  = times.ctime_sec;
                    stat_out->ctime_nsec = times.ctime_nsec;

                    co_return 0;
                }

                if ((view.stat_flags() & STATX_NOFOLLOW) != 0 &&
                    info.type == fs::directory_lnk) {
                    char target[fs::path_max]{};

                    auto link =
                        co_await fs::read_symlink(resolved, target, sizeof target);

                    if (!link)
                        co_return static_cast<i32>(error_errno(link.error));

                    if (link.value < 0)
                        co_return static_cast<i32>(link.value);

                    fill_node_stat(info, stat_out);

                    stat_out->size = static_cast<u64>(link.value);

                    co_return 0;
                }

                // A socket's metadata lives in the binding registry, not in
                // an open endpoint.  Opening the path here would take and
                // release a handle on the bound socket, and releasing the
                // last handle unregisters the name.  A query must not mutate
                // the binding, so fill its stat directly from the node.
                if (info.type == fs::directory_sock || info.type == fs::directory_dir) {
                    fill_node_stat(info, stat_out);

                    co_return 0;
                }

                long open_error = 0;

                auto opened = co_await fs::open_path(resolved, 0, &open_error);

                if (!opened || !opened.value) {
                    // An implicit directory is still a directory even when the
                    // backend has no openable node record for it.
                    char child[256]{};

                    fs::file_type child_type = fs::directory_unknown;

                    if (fs::read_directory_sync(resolved, 0, child, sizeof child,
                                                &child_type, nullptr) <= 0)
                        co_return static_cast<i32>(open_error != 0 ? open_error
                                                                   : -ENOENT);

                    fill_node_stat(info, stat_out);

                    stat_out->dev = fs::node_device(resolved);
                    stat_out->ino = fs::node_inode(resolved);

                    co_return 0;
                }

                handle = opened.value;
            }
            else {
                handle = file_for(view.fd_or_dirfd());
                if (!handle)
                    co_return -EBADF;

                identity_path = handle->path();
            }

            const char* const path_only = path_only_path(*handle);

            if (!handle->parent() && path_only == nullptr)
                co_return -ENOSYS;

            long size = handle->parent() ? handle->size() : 0;

            // An unseekable file (tty, pipe, socket) has no byte size; that is
            // metadata, not an error, so fstat still succeeds with st_size 0.
            if (size == -ESPIPE)
                size = 0;
            else if (size < 0)
                co_return static_cast<i32>(size);

            // The range was validated above; this is the write it licensed.
            // Timestamps come from the backing file and stay at their
            // documented zero when the filesystem records none.
            auto* stat_out = reinterpret_cast<astia_stat*>(out.value.get());

            __builtin_memset(stat_out, 0, sizeof *stat_out);

            const fs::file_timestamps times = path_only != nullptr
                                                  ? fs::node_timestamps(path_only)
                                                  : handle->timestamps();

            stat_out->dev        = fs::node_device(*handle);
            stat_out->ino        = fs::node_inode(*handle);
            stat_out->nlink      = handle_nlink(*handle);
            stat_out->size       = static_cast<u64>(size);
            stat_out->blocks     = (static_cast<u64>(size) + 511u) / 512u;
            stat_out->mode       = mapper<fs::file_mode>::to(handle->mode());
            stat_out->uid        = static_cast<u32>(handle_uid(*handle));
            stat_out->gid        = static_cast<u32>(handle_gid(*handle));
            stat_out->rdev       = node_rdev(identity_path);
            stat_out->atime_sec  = times.atime_sec;
            stat_out->atime_nsec = times.atime_nsec;
            stat_out->mtime_sec  = times.mtime_sec;
            stat_out->mtime_nsec = times.mtime_nsec;
            stat_out->ctime_sec  = times.ctime_sec;
            stat_out->ctime_nsec = times.ctime_nsec;

            co_return 0;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor statx_descriptor = statx::descriptor;
} // namespace astia::io::aio::operations
