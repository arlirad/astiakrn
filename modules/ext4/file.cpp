#include <astia/api/errno.h>
#include <astia/mapping.hpp>

#include "ext4.hpp"
#include "task_result.hpp"

#include <new>

namespace astia::ext4 {
    file::~file() {
        if (_owner != nullptr)
            _owner->release_inode_reference(_node.number);
    }

    mm::shptr<file> file::create(mount* owner, const inode_record& node) {
        if (owner == nullptr || !owner->acquire_inode(node.number))
            return {};

        auto handle = mm::share<file>(owner, node);
        if (!handle) {
            bool changed = false;

            (void) owner->release_inode(node.number, changed);
        }

        return handle;
    }

    core::task<i64> file::readv(span<const fs::buffer> buffers, u64 offset,
                                core::cltoken token, bool nonblock) {
        (void) nonblock;

        if (_owner == nullptr)
            co_return error_t::ebadf;

        if (!_owner->refresh_inode(_node))
            co_return error_t::eio;

        if (!_node.is_regular())
            co_return error_from_errno(_node.is_directory() ? EISDIR : EINVAL);

        i64 total = 0;

        for (usz i = 0; i < buffers.size(); ++i) {
            const fs::buffer& entry = buffers[i];

            if (entry.length == 0)
                continue;

            if (token.canceled()) {
                if (total != 0)
                    co_return total;

                co_return error_t::ecanceled;
            }

            if (entry.length > static_cast<usz>(~u32{0})) {
                if (total != 0)
                    co_return total;

                co_return error_t::erange;
            }

            auto result = co_await _owner->read_file_async(
                _node, entry.data, static_cast<u32>(entry.length),
                offset + static_cast<u64>(total), token);
            if (!result) {
                if (total != 0)
                    co_return total;

                co_return result.error;
            }

            if (result.value < 0) {
                if (total != 0)
                    co_return total;

                co_return error_from_errno(-result.value);
            }

            total += result.value;

            if (token.canceled()) {
                if (total != 0)
                    co_return total;

                co_return error_t::ecanceled;
            }

            if (static_cast<usz>(result.value) < entry.length)
                break;
        }

        co_return total;
    }

    core::task<i64> file::writev(span<const fs::buffer> buffers, u64 offset,
                                 core::cltoken token, bool nonblock) {
        // An O_NONBLOCK regular-file write cannot be rejected at submission:
        // the coroutine path never spins, it suspends and is resumed by the
        // device completion, so `nonblock` means "do not busy-wait".
        (void) nonblock;

        if (_owner == nullptr)
            co_return error_t::ebadf;

        if (_owner->read_only())
            co_return error_t::erofs;

        if (!_owner->refresh_inode(_node))
            co_return error_t::eio;

        if (!_node.is_regular())
            co_return error_from_errno(_node.is_directory() ? EISDIR : EINVAL);

        usz total_input = 0;

        for (usz index = 0; index < buffers.size(); ++index) {
            const fs::buffer& entry = buffers[index];

            if (entry.length > static_cast<usz>(~u32{0}))
                co_return error_t::erange;

            if (entry.length > ~usz{0} - total_input)
                co_return error_t::erange;

            total_input += entry.length;
        }

        if (total_input == 0)
            co_return i64{0};

        const u32 block_size = _owner->block_size();
        usz       staging_capacity =
            total_input < 65536 ? total_input : static_cast<usz>(65536);

        if (block_size != 0 && block_size <= 4096) {
            const usz rounded =
                (staging_capacity + block_size - 1) / block_size * block_size;

            staging_capacity = rounded < 65536 ? rounded : 65536;

            if (staging_capacity < block_size)
                staging_capacity = block_size;
        }

        auto* staging = new (std::nothrow) u8[staging_capacity];
        if (staging == nullptr)
            co_return error_t::enomem;

        struct staging_guard {
            u8* data;

            ~staging_guard() {
                delete[] data;
            }
        } guard{staging};

        u64 staged_offset = offset;
        usz staged        = 0;
        i64 total         = 0;

        for (usz index = 0; index < buffers.size(); ++index) {
            const fs::buffer& entry = buffers[index];

            if (entry.length == 0)
                continue;

            if (token.canceled()) {
                if (total != 0)
                    co_return total;

                co_return error_t::ecanceled;
            }

            const auto* source = static_cast<const u8*>(entry.data);

            usz left = entry.length;

            while (left != 0) {
                usz threshold = staging_capacity;

                if (block_size != 0 && block_size <= 4096) {
                    const u32 remainder = static_cast<u32>(staged_offset % block_size);

                    threshold = remainder != 0
                                    ? block_size - remainder
                                    : (staging_capacity / block_size) * block_size;
                }

                if (threshold > staging_capacity)
                    threshold = staging_capacity;

                const usz room   = threshold - staged;
                const usz amount = left < room ? left : room;

                for (usz i = 0; i < amount; ++i) {
                    staging[staged + i] = source[i];
                }

                source += amount;
                left -= amount;
                staged += amount;

                if (staged != threshold)
                    continue;

                auto result = co_await _owner->write_file_async(
                    _node, staging, static_cast<u32>(staged), staged_offset, token);
                if (!result) {
                    if (total != 0)
                        co_return total;

                    co_return result.error;
                }

                if (result.value < 0) {
                    if (total != 0)
                        co_return total;

                    co_return error_from_errno(-result.value);
                }

                total += result.value;
                staged_offset += static_cast<u64>(result.value);

                if (static_cast<usz>(result.value) < staged)
                    co_return total;

                staged = 0;

                if (token.canceled()) {
                    if (total != 0)
                        co_return total;

                    co_return error_t::ecanceled;
                }
            }
        }

        if (staged != 0) {
            auto result = co_await _owner->write_file_async(
                _node, staging, static_cast<u32>(staged), staged_offset, token);
            if (!result) {
                if (total != 0)
                    co_return total;

                co_return result.error;
            }

            if (result.value < 0) {
                if (total != 0)
                    co_return total;

                co_return error_from_errno(-result.value);
            }

            total += result.value;
        }

        co_return total;
    }

    long file::read_ready(void* buffer, u32 length, u64 offset) {
        if (_owner == nullptr)
            return -EIO;

        if (!_owner->refresh_inode(_node))
            return -EIO;

        if (!_node.is_regular())
            return _node.is_directory() ? -EISDIR : -EINVAL;

        return _owner->read_file(_node, buffer, length, offset);
    }

    long file::write_ready(const void* buffer, u32 length, u64 offset) {
        if (_owner == nullptr)
            return -EIO;

        if (!_owner->refresh_inode(_node))
            return -EIO;

        if (_owner->read_only())
            return -EROFS;

        if (!_node.is_regular())
            return _node.is_directory() ? -EISDIR : -EINVAL;

        return _owner->write_file(_node, buffer, length, offset);
    }

    long file::size() const {
        if (_owner == nullptr)
            return -EIO;

        const u64 on_disk = _owner->inode_size(_node.number);

        return on_disk > static_cast<u64>(~i64{0} >> 1) ? -EOVERFLOW
                                                        : static_cast<long>(on_disk);
    }

    fs::file_mode file::mode() const {
        return mount::vfs_mode(_node);
    }

    long file::truncate_sync(u64 length) {
        if (_owner == nullptr)
            return -EIO;

        if (!_owner->refresh_inode(_node))
            return -EIO;

        return _owner->truncate_file(_node, length);
    }

    core::task<i64> file::truncate(u64 length, core::cltoken token) {
        if (_owner == nullptr)
            co_return -EIO;

        if (!task_ok(co_await _owner->refresh_inode_async(_node, token)))
            co_return -EIO;

        const long result =
            task_code(co_await _owner->truncate_file_async(_node, length, token));

        co_return static_cast<i64>(result);
    }

    core::task<long> file::chmod_async(fs::file_permissions permissions) {
        if (_owner == nullptr)
            co_return -EIO;

        if (!task_ok(co_await _owner->refresh_inode_async(_node, {})))
            co_return -EIO;

        auto result = co_await _owner->chmod_node_async(_node, permissions);

        co_return task_code(result);
    }

    core::task<long> file::chown_async(uid_t uid, gid_t gid) {
        if (_owner == nullptr)
            co_return -EIO;

        if (!task_ok(co_await _owner->refresh_inode_async(_node, {})))
            co_return -EIO;

        auto result = co_await _owner->chown_node_async(_node, uid, gid);

        co_return task_code(result);
    }

    core::task<long> file::touch_async(const fs::file_timestamps& times) {
        if (_owner == nullptr)
            co_return -EIO;

        if (!task_ok(co_await _owner->refresh_inode_async(_node, {})))
            co_return -EIO;

        auto result = co_await _owner->touch_node_async(_node, times);

        co_return task_code(result);
    }

    core::task<i64> file::sync(core::cltoken token) {
        (void) token;

        if (_owner == nullptr)
            co_return -EIO;

        if (_owner->read_only())
            co_return -EROFS;

        co_return _owner->sync() ? i64{0} : -EIO;
    }

    long file::chmod(fs::file_permissions permissions) {
        if (_owner == nullptr)
            return -EIO;

        if (!_owner->refresh_inode(_node))
            return -EIO;

        return _owner->chmod_node(_node, permissions);
    }

    long file::chown(uid_t uid, gid_t gid) {
        if (_owner == nullptr)
            return -EIO;

        if (!_owner->refresh_inode(_node))
            return -EIO;

        return _owner->chown_node(_node, uid, gid);
    }

    long file::touch(const fs::file_timestamps& times) {
        if (_owner == nullptr)
            return -EIO;

        if (!_owner->refresh_inode(_node))
            return -EIO;

        return _owner->touch_node(_node, times);
    }

    fs::file_timestamps file::timestamps() const {
        return mount::timestamps_of(_node);
    }

    u64 file::mtime_sec() const {
        return _node.mtime_time().seconds;
    }

    u64 file::mtime_nsec() const {
        return _node.mtime_time().nanoseconds;
    }
} // namespace astia::ext4
