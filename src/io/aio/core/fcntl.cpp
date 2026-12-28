#include <astia/fs/mount.hpp>

#include "common.hpp"
#include "fs/locks.hpp"

namespace astia::io::aio::operations {
    namespace {
        struct fcntl_view : op_view {
            using op_view::op_view;

            u32 command() const {
                return op_flags();
            }

            memory::user_ptr<astia_flock> lock() const {
                return memory::user_ptr<astia_flock>(address());
            }
        };

        /// Apply an F_GETLK/F_SETLK/F_SETLKW request.  The byte range is
        /// relative to the start of the file; SEEK_CUR/SEEK_END would need
        /// the stream position, which the userspace layer resolves itself.
        long record_lock(const fs::open_file& handle, proc::process& owner,
                         fcntl_view view) {
            if (view.length() != sizeof(astia_flock))
                return -EINVAL;

            const auto user = view.lock().validate_for(&owner);
            if (!user)
                return -EFAULT;

            astia_flock request{};

            if (!memory::copy_in(&owner, &request, user.value.bytes()))
                return -EFAULT;

            if (request.l_whence != 0 || request.l_start < 0 || request.l_len < 0)
                return -EINVAL;

            const u32 device =
                handle.mount_owner() != nullptr ? handle.mount_owner()->device() : 0;
            const u64 inode  = fs::node_inode(handle);
            const u32 pid    = raw_id(owner.pid());
            const u64 start  = static_cast<u64>(request.l_start);
            const u64 length = static_cast<u64>(request.l_len);

            if (view.command() == ASTIA_F_GETLK) {
                fs::locks::conflict found{};

                const long rc = fs::locks::get(device, inode, pid, request.l_type, start,
                                               length, found);

                if (rc < 0)
                    return rc;

                request.l_type   = static_cast<int16_t>(found.type);
                request.l_start  = static_cast<int64_t>(found.start);
                request.l_len    = static_cast<int64_t>(found.length);
                request.l_pid    = static_cast<int32_t>(found.pid);
                request.l_whence = 0;

                if (!memory::copy_out_for(&owner, user.value.bytes(), &request))
                    return -EFAULT;

                return 0;
            }

            return fs::locks::set(device, inode, pid, request.l_type, start, length);
        }
    } // namespace

    struct fcntl : handler<fcntl, opcode::fcntl, fcntl_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               fcntl_view view, [[maybe_unused]] core::cltoken token) noexcept {
            proc::process* current = owner_of(slot);
            auto           mapped  = mapper<fd_t>::from(view.fd());

            if (current == nullptr || !mapped.has_value ||
                !current->descriptor(mapped.value))
                co_return -EBADF;

            const u32 argument = view.aux();

            switch (view.command()) {
            case ASTIA_F_DUPFD:
            case ASTIA_F_DUPFD_CLOEXEC: {
                if (static_cast<i32>(argument) < 0)
                    co_return -EINVAL;

                const u32 flags =
                    view.command() == ASTIA_F_DUPFD_CLOEXEC ? ASTIA_FD_CLOEXEC : 0;

                const auto result = current->duplicate_descriptor(
                    mapped.value, fd_t{static_cast<i32>(argument)}, flags);

                co_return result ? result.value.value : -EMFILE;
            }
            case ASTIA_F_GETFD:
                co_return static_cast<i32>(current->descriptor_flags(mapped.value));
            case ASTIA_F_SETFD:
                if ((argument & ~ASTIA_FD_CLOEXEC) != 0)
                    co_return -EINVAL;

                if (!current->set_descriptor_flags(mapped.value, argument))
                    co_return -EBADF;

                co_return 0;
            case ASTIA_F_GETFL: {
                const u32 flags = current->descriptor(mapped.value)->flags();
                u32       result;

                if ((flags & fs::pipe_write_endpoint_flag) != 0)
                    result = ASTIA_AIO_O_WRONLY;
                else if ((flags & fs::pipe_read_endpoint_flag) != 0)
                    result = ASTIA_AIO_O_RDONLY;
                else
                    result = (flags & ASTIA_AIO_O_ACCMODE) == ASTIA_AIO_O_RDWR
                                 ? ASTIA_AIO_O_RDWR
                                 : ((flags & ASTIA_AIO_O_WRONLY) ? ASTIA_AIO_O_WRONLY
                                                                 : ASTIA_AIO_O_RDONLY);

                if (flags & static_cast<u32>(fs::open_file_status_flags::append))
                    result |= ASTIA_O_APPEND;

                if (flags & static_cast<u32>(fs::open_file_status_flags::nonblock))
                    result |= ASTIA_O_NONBLOCK;

                co_return static_cast<i32>(result);
            }
            case ASTIA_F_SETFL: {
                auto handle = current->descriptor(mapped.value);

                handle->set_status_flags(
                    (argument & ASTIA_O_APPEND
                         ? static_cast<u32>(fs::open_file_status_flags::append)
                         : 0u) |
                    (argument & ASTIA_O_NONBLOCK
                         ? static_cast<u32>(fs::open_file_status_flags::nonblock)
                         : 0u));

                co_return 0;
            }
            case ASTIA_F_GETLK:
            case ASTIA_F_SETLK:
            case ASTIA_F_SETLKW: {
                auto handle = current->descriptor(mapped.value);

                co_return static_cast<i32>(record_lock(*handle, *current, view));
            }
            default:
                co_return -EINVAL;
            }
        }
    };

    extern const operation_descriptor fcntl_descriptor = fcntl::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(fcntl);
} // namespace astia::io::aio::operations
