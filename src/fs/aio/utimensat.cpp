#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    namespace {
        struct requested_times {
            bool                set_atime  = false;
            bool                set_mtime  = false;
            bool                need_owner = false;
            bool                need_now   = false;
            fs::file_timestamps value{};
        };

        bool is_valid_nanoseconds(i64 nsec) {
            return nsec == ASTIA_UTIME_NOW || nsec == ASTIA_UTIME_OMIT ||
                   (nsec >= 0 && nsec < static_cast<i64>(nanoseconds_per_second));
        }

        long add_time(const astia_timespec& source, bool atime, requested_times& times) {
            if (!is_valid_nanoseconds(source.tv_nsec))
                return -EINVAL;

            if (source.tv_nsec == ASTIA_UTIME_OMIT)
                return 0;

            if (atime)
                times.set_atime = true;
            else
                times.set_mtime = true;

            if (source.tv_nsec == ASTIA_UTIME_NOW) {
                times.need_now = true;

                return 0;
            }

            times.need_owner = true;

            if (atime) {
                times.value.atime_sec  = static_cast<u64>(source.tv_sec);
                times.value.atime_nsec = static_cast<u64>(source.tv_nsec);
            }
            else {
                times.value.mtime_sec  = static_cast<u64>(source.tv_sec);
                times.value.mtime_nsec = static_cast<u64>(source.tv_nsec);
            }

            return 0;
        }
    } // namespace

    struct utimensat_view : op_view {
        using op_view::op_view;

        int32_t dirfd() const {
            return fd();
        }

        u64 times() const {
            return offset();
        }

        memory::user_ptr<char> path() const {
            return memory::user_ptr<char>(address());
        }

        u32 flags() const {
            return op_flags();
        }
    };

    struct utimensat : handler<utimensat, opcode::utimensat, utimensat_view> {
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             utimensat_view                    view,
                                             core::cltoken token) noexcept {
            // A null path is the futimens form: dirfd is then the open file.
            const bool by_fd = view.address() == 0;

            auto* const current = owner_of(slot);
            if (current == nullptr)
                co_return -ESRCH;

            char path[fs::path_max];

            if (!by_fd) {
                long copy_rc = copy_user_string(current, path, sizeof path, view.path());
                if (copy_rc < 0)
                    co_return static_cast<i32>(copy_rc);
            }

            if ((view.flags() & ~static_cast<u32>(AT_SYMLINK_NOFOLLOW)) != 0)
                co_return -EINVAL;

            const bool follow_final = (view.flags() & AT_SYMLINK_NOFOLLOW) == 0;

            char resolved[fs::path_max];

            fs::node_metadata info{};

            mm::shptr<fs::open_file> handle;

            if (by_fd) {
                auto mapped_fd = mapper<fd_t>::from(view.dirfd());
                if (!mapped_fd)
                    co_return -EBADF;

                handle = current->descriptor(mapped_fd.value);
                if (!handle)
                    co_return -EBADF;

                info.timestamps = handle->timestamps();
                info.uid        = handle_uid(*handle);
            }
            else {
                auto resolved_result = co_await resolve_at(
                    current, view.dirfd(), path, resolved, sizeof resolved, follow_final);

                const long resolve_rc =
                    resolved_result
                        ? resolved_result.value
                        : static_cast<long>(error_errno(resolved_result.error));
                if (resolve_rc < 0)
                    co_return (i32) resolve_rc;

                auto info_result = co_await fs::node_info(resolved, info);

                if (!info_result || info_result.value < 0)
                    co_return info_result&& info_result.value == -ENOENT ? -ENOENT : -EIO;
            }

            astia_timespec input[2] = {
                {0, ASTIA_UTIME_NOW},
                {0, ASTIA_UTIME_NOW},
            };

            if (view.times() != 0) {
                auto source = memory::user_ptr<astia_timespec>(view.times())
                                  .validate_for(current, 2);
                if (!source)
                    co_return -EFAULT;

                if (!memory::copy_in(current, input, source.value.bytes(2)))
                    co_return -EFAULT;
            }

            requested_times requested;

            requested.value = info.timestamps;

            long add_rc = add_time(input[0], true, requested);
            if (add_rc >= 0)
                add_rc = add_time(input[1], false, requested);

            if (add_rc < 0)
                co_return static_cast<i32>(add_rc);

            if (!requested.set_atime && !requested.set_mtime)
                co_return 0;

            if (requested.need_owner) {
                const uid_t owner = info.uid;

                if (current->euid() != 0 && current->euid() != static_cast<u32>(owner))
                    co_return -EPERM;
            }
            else if (by_fd) {
                if (current->euid() != 0 &&
                    current->euid() != static_cast<u32>(info.uid) &&
                    !fs::open_file_writable(handle->flags()))
                    co_return -EACCES;
            }
            else {
                auto writable = co_await owner_or_writable(current, resolved);

                if (!writable || !writable.value)
                    co_return -EACCES;
            }

            if (requested.need_now) {
                u64 now_sec  = 0;
                u64 now_nsec = 0;

                if (!memory::realtime_now(now_sec, now_nsec))
                    co_return -EIO;

                if (requested.set_atime && input[0].tv_nsec == ASTIA_UTIME_NOW) {
                    requested.value.atime_sec  = now_sec;
                    requested.value.atime_nsec = now_nsec;
                }

                if (requested.set_mtime && input[1].tv_nsec == ASTIA_UTIME_NOW) {
                    requested.value.mtime_sec  = now_sec;
                    requested.value.mtime_nsec = now_nsec;
                }
            }

            if (by_fd) {
                if (!handle->parent())
                    co_return -ENOSYS;

                auto result = co_await handle->parent()->touch_async(requested.value);

                co_return result ? static_cast<i32>(result.value)
                                 : static_cast<i32>(error_errno(result.error));
            }

            auto result =
                co_await fs::touch_path(resolved, requested.value, follow_final, token);

            co_return static_cast<i32>(result ? result.value : error_errno(result.error));
        }
    };

    extern const operation_descriptor utimensat_descriptor = utimensat::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(utimensat);
} // namespace astia::io::aio::operations
