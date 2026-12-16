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
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             statx_view                        view,
                                             core::cltoken token) noexcept {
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

            // The operation can park on filesystem I/O, so the caller's range
            // may be unmapped before the result is written.  Build in kernel
            // memory and publish through the validating copy-out.
            astia_stat result{};

            auto publish = [&view](const astia_stat& value) -> long {
                if (!memory::copy_out_for(proc::current_process(),
                                          span<u8>::bytes(view.out(), sizeof value),
                                          &value))
                    return -EFAULT;

                return 0;
            };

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
                    (view.stat_flags() & STATX_NOFOLLOW) == 0, token);
                if (!resolved_rc)
                    co_return static_cast<i32>(error_errno(resolved_rc.error));

                if (resolved_rc.value < 0)
                    co_return static_cast<i32>(resolved_rc.value);

                identity_path = resolved;

                fs::node_metadata info{};

                auto info_rc = co_await fs::node_info(resolved, info, token);

                if (!info_rc || info_rc.value < 0) {
                    // Some implicit directories have no standalone node
                    // record; keep the historical probe through the listing.
                    char child[256]{};

                    fs::file_type child_type = fs::directory_unknown;

                    const auto listed = co_await fs::read_directory(
                        resolved, 0, child, sizeof child, &child_type, nullptr, token);

                    if (!listed || listed.value <= 0)
                        co_return !info_rc ? static_cast<i32>(error_errno(info_rc.error))
                                           : static_cast<i32>(info_rc.value);

                    result = {};

                    result.dev   = fs::node_device(resolved);
                    result.ino   = fs::node_inode(resolved);
                    result.nlink = 1;
                    result.mode  = mapper<fs::file_mode>::to(fs::node_mode(resolved));
                    result.uid   = static_cast<u32>(fs::node_uid(resolved));
                    result.gid   = static_cast<u32>(fs::node_gid(resolved));

                    const fs::file_timestamps times = fs::node_timestamps(resolved);

                    result.atime_sec  = times.atime_sec;
                    result.atime_nsec = times.atime_nsec;
                    result.mtime_sec  = times.mtime_sec;
                    result.mtime_nsec = times.mtime_nsec;
                    result.ctime_sec  = times.ctime_sec;
                    result.ctime_nsec = times.ctime_nsec;

                    co_return publish(result);
                }

                if ((view.stat_flags() & STATX_NOFOLLOW) != 0 &&
                    info.type == fs::directory_lnk) {
                    char target[fs::path_max]{};

                    auto link =
                        co_await fs::read_symlink(resolved, target, sizeof target, token);

                    if (!link)
                        co_return static_cast<i32>(error_errno(link.error));

                    if (link.value < 0)
                        co_return static_cast<i32>(link.value);

                    fill_node_stat(info, &result);

                    result.size = static_cast<u64>(link.value);

                    co_return publish(result);
                }

                // A socket's metadata lives in the binding registry, not in
                // an open endpoint.  Opening the path here would take and
                // release a handle on the bound socket, and releasing the
                // last handle unregisters the name.  A query must not mutate
                // the binding, so fill its stat directly from the node.
                if (info.type == fs::directory_sock || info.type == fs::directory_dir) {
                    fill_node_stat(info, &result);

                    co_return publish(result);
                }

                long open_error = 0;

                auto opened = co_await fs::open_path(resolved, 0, &open_error, token);

                if (!opened || !opened.value) {
                    // An implicit directory is still a directory even when the
                    // backend has no openable node record for it.
                    char child[256]{};

                    fs::file_type child_type = fs::directory_unknown;

                    const auto listed = co_await fs::read_directory(
                        resolved, 0, child, sizeof child, &child_type, nullptr, token);

                    if (!listed || listed.value <= 0)
                        co_return static_cast<i32>(open_error != 0 ? open_error
                                                                   : -ENOENT);

                    fill_node_stat(info, &result);

                    result.dev = fs::node_device(resolved);
                    result.ino = fs::node_inode(resolved);

                    co_return publish(result);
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

            // Timestamps come from the backing file and stay at their
            // documented zero when the filesystem records none.
            result = {};

            const fs::file_timestamps times = path_only != nullptr
                                                  ? fs::node_timestamps(path_only)
                                                  : handle->timestamps();

            result.dev        = fs::node_device(*handle);
            result.ino        = fs::node_inode(*handle);
            result.nlink      = handle_nlink(*handle);
            result.size       = static_cast<u64>(size);
            result.blocks     = (static_cast<u64>(size) + 511u) / 512u;
            result.mode       = mapper<fs::file_mode>::to(handle->mode());
            result.uid        = static_cast<u32>(handle_uid(*handle));
            result.gid        = static_cast<u32>(handle_gid(*handle));
            result.rdev       = node_rdev(identity_path);
            result.atime_sec  = times.atime_sec;
            result.atime_nsec = times.atime_nsec;
            result.mtime_sec  = times.mtime_sec;
            result.mtime_nsec = times.mtime_nsec;
            result.ctime_sec  = times.ctime_sec;
            result.ctime_nsec = times.ctime_nsec;

            co_return publish(result);
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor statx_descriptor = statx::descriptor;
} // namespace astia::io::aio::operations
