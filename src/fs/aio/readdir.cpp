#include "../../io/aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct readdir_view : op_view {
        using op_view::op_view;

        int32_t dirfd() const {
            return fd();
        }

        u64 index() const {
            return offset();
        }

        u64 out() const {
            return address();
        }

        u32 flags() const {
            return op_flags();
        }
    };

    struct readdir : handler<readdir, opcode::readdir, readdir_view> {
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             readdir_view                      view,
                                             core::cltoken token) noexcept {
            const bool by_handle = (view.flags() & ASTIA_AIO_READDIR_FD) != 0;

            char path[fs::path_max];
            char resolved[fs::path_max];

            fs::file_type type = fs::directory_unknown;
            astia_dirent  result{};

            mm::shptr<fs::open_file> handle;

            u64  index;
            u64  inode = 0;
            long rc;

            if (by_handle) {
                handle = file_for(view.dirfd());
                if (!handle)
                    co_return -EBADF;

                if (!handle->mode().is_directory())
                    co_return -ENOTDIR;

                if (!fs::open_file_readable(handle->flags()))
                    co_return -EBADF;

                index = view.index();
            }
            else {
                long copy_rc = copy_user_string(path, sizeof path,
                                                memory::user_ptr<char>(view.index()));
                if (copy_rc < 0)
                    co_return static_cast<i32>(copy_rc);

                auto* current = proc::current_process();
                if (current == nullptr)
                    co_return -ESRCH;

                auto resolved_result = co_await resolve_at(
                    current, AT_FDCWD, path, resolved, sizeof resolved, true, token);

                const long resolve_rc =
                    resolved_result
                        ? resolved_result.value
                        : static_cast<long>(error_errno(resolved_result.error));
                if (resolve_rc < 0)
                    co_return (i32) resolve_rc;

                auto listable = co_await directory_listable(current, resolved);

                if (!listable || !listable.value)
                    co_return -EACCES;

                index = view.dirfd() < 0 ? 0 : static_cast<u64>(view.dirfd());
            }

            if ((view.flags() & ASTIA_AIO_READDIR_BATCH) != 0) {
                if (!by_handle || view.length() < sizeof(astia_dirent))
                    co_return -EINVAL;

                if (!memory::user_span_writable_ok(
                        span<u8>::bytes(view.out(), view.length())))
                    co_return -EFAULT;

                const u32 capacity = view.length() / sizeof(astia_dirent);

                u32 written  = 0;
                u64 position = index;

                while (written < capacity) {
                    astia_dirent  entry{};
                    fs::file_type entry_type = fs::directory_unknown;

                    u64 entry_inode = 0;

                    auto read_result = co_await fs::read_directory(
                        handle, position, entry.name, sizeof entry.name, &entry_type,
                        &entry_inode, token);

                    const long entry_rc =
                        read_result ? read_result.value
                                    : static_cast<long>(error_errno(read_result.error));

                    if (entry_rc < 0)
                        co_return written != 0 ? static_cast<i32>(written)
                                               : static_cast<i32>(entry_rc);

                    if (entry_rc == 0)
                        break;

                    entry.type = static_cast<u32>(entry_type);
                    entry.ino  = entry_inode;

                    u32 length = 0;

                    while (length < sizeof entry.name && entry.name[length] != '\0') {
                        ++length;
                    }

                    entry.namelen = length;

                    const u64 destination =
                        view.out() + static_cast<u64>(written) * sizeof(astia_dirent);

                    if (!memory::copy_out(span<u8>::bytes(destination, sizeof entry),
                                          &entry))
                        co_return written != 0 ? static_cast<i32>(written) : -EFAULT;

                    ++written;
                    ++position;
                }

                co_return static_cast<i32>(written);
            }

            const auto out = memory::user_ptr<astia_dirent>(view.out()).validate();
            if (!out)
                co_return -EFAULT;

            optional<long> read_result;

            if (by_handle)
                read_result = co_await fs::read_directory(
                    handle, index, result.name, sizeof result.name, &type, &inode, token);
            else
                read_result =
                    co_await fs::read_directory(resolved, index, result.name,
                                                sizeof result.name, &type, &inode, token);

            rc = read_result ? read_result.value
                             : static_cast<long>(error_errno(read_result.error));

            result.type = static_cast<u32>(type);
            result.ino  = inode;

            if (rc > 0) {
                u32 length = 0;

                while (length < sizeof result.name && result.name[length] != '\0') {
                    ++length;
                }

                result.namelen = length;
            }

            if (!memory::copy_out(out.value.bytes(), &result))
                co_return -EFAULT;

            co_return static_cast<i32>(rc);
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor readdir_descriptor = readdir::descriptor;
} // namespace astia::io::aio::operations
