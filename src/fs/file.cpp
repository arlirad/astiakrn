#include <astia/api/errno.h>
#include <astia/fs/file.hpp>

namespace astia::fs {
    file::~file() = default;

    long file::submit(io::request& request) {
        // Synchronous default: a node that finishes inline answers with
        // whatever its read()/write() returns.  A 0 from it here is not the
        // device contract's "park me" — a file has no device to resume it,
        // and end of file is exactly a completion with nothing moved — so it
        // is marked complete before the engine can mistake the two and wait
        // for a resume that never comes.  A node that genuinely can be "not
        // ready" overrides submit(), parks, and resumes by stage instead.
        mm::kernel_mapping mapping;
        void*              buffer = nullptr;

        if (!request.map_buffer(mapping, buffer))
            return -ENOMEM;

        const long result = request.direction() == io::direction::input
                                ? read_ready(buffer, request.length(), request.offset())
                                : write_ready(buffer, request.length(), request.offset());
        if (result == 0)
            request.complete(true);

        return result;
    }

    void file::cancel(io::request& request) {
        _pending.cancel(request);
    }

    long file::acquire_controlling_terminal(i32) {
        return -ENOTTY;
    }

    long file::size() const {
        return -ESPIPE;
    }

    u32 file::block_size() const {
        return 0;
    }

    u32 file::max_transfer() const {
        return 0;
    }

    file_mode file::mode() const {
        return file_mode(file_type::regular, default_file_permissions);
    }

    u64 file::inode() const {
        return 0;
    }

    u32 file::nlink() const {
        return 1;
    }

    uid_t file::uid() const {
        return {};
    }

    gid_t file::gid() const {
        return {};
    }

    long file::chmod(file_permissions) {
        return -ENOSYS;
    }

    long file::chown(uid_t, gid_t) {
        return -ENOSYS;
    }

    file_timestamps file::timestamps() const {
        return {};
    }

    u64 file::mtime_sec() const {
        return 0;
    }

    u64 file::mtime_nsec() const {
        return 0;
    }

    long file::touch(const file_timestamps&) {
        return -EROFS;
    }

    long file::accessed() {
        return 0;
    }

    void file::duplicate(u32) {}

    core::task<long> file::chmod_async(file_permissions permissions) {
        co_return chmod(permissions);
    }

    core::task<long> file::chown_async(uid_t owner, gid_t group) {
        co_return chown(owner, group);
    }

    core::task<long> file::touch_async(const file_timestamps& times) {
        co_return touch(times);
    }

    void file::close(u32) {}
} // namespace astia::fs
