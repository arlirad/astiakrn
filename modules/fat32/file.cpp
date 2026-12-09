#include <astia/mapping.hpp>

#include "fat32.hpp"

namespace astia::fat {
    file::~file() {
        if (_owner != nullptr)
            _owner->release_cluster(_node.start_cluster);
    }

    mm::shptr<file> file::create(mount* owner, const node_record& node) {
        if (owner == nullptr || !node.valid)
            return {};

        if (!owner->acquire_cluster(node.start_cluster, node.size))
            return {};

        auto handle = mm::share<file>(owner, node);
        if (!handle)
            owner->release_cluster(node.start_cluster);

        return handle;
    }

    optional<fs::readable&> file::as_readable() {
        return _node.is_directory() ? optional<fs::readable&>{}
                                    : optional<fs::readable&>(*this);
    }

    optional<fs::writable&> file::as_writable() {
        return _node.is_directory() ? optional<fs::writable&>{}
                                    : optional<fs::writable&>(*this);
    }

    optional<fs::truncatable&> file::as_truncatable() {
        return _node.is_directory() ? optional<fs::truncatable&>{}
                                    : optional<fs::truncatable&>(*this);
    }

    optional<fs::syncable&> file::as_syncable() {
        return _node.is_directory() ? optional<fs::syncable&>{}
                                    : optional<fs::syncable&>(*this);
    }

    core::task<i64> file::readv(span<const fs::buffer> buffers, u64 offset,
                                core::cltoken token, bool nonblock) {
        (void) nonblock;

        if (_owner == nullptr)
            co_return error_t::ebadf;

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

            const i64 moved = co_await checked(
                _owner->read_file_async(_node, entry.data, static_cast<u32>(entry.length),
                                        offset + static_cast<u64>(total), token));
            if (moved < 0) {
                if (total != 0)
                    co_return total;

                co_return error_from_errno(-moved);
            }

            total += moved;

            if (token.canceled()) {
                if (total != 0)
                    co_return total;

                co_return error_t::ecanceled;
            }

            if (static_cast<usz>(moved) < entry.length)
                break;
        }

        co_return total;
    }

    core::task<i64> file::writev(span<const fs::buffer> buffers, u64 offset,
                                 core::cltoken token, bool nonblock) {
        (void) nonblock;

        if (_owner == nullptr)
            co_return error_t::ebadf;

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

            const i64 moved = co_await checked(_owner->write_file_async(
                _node, entry.data, static_cast<u32>(entry.length),
                offset + static_cast<u64>(total), token));
            if (moved < 0) {
                if (total != 0)
                    co_return total;

                co_return error_from_errno(-moved);
            }

            total += moved;

            if (token.canceled()) {
                if (total != 0)
                    co_return total;

                co_return error_t::ecanceled;
            }

            if (static_cast<usz>(moved) < entry.length)
                break;
        }

        co_return total;
    }

    core::task<i64> file::truncate(u64 length, core::cltoken token) {
        if (_owner == nullptr)
            co_return error_t::ebadf;

        co_return co_await checked(_owner->truncate_file_async(_node, length, token));
    }

    core::task<i64> file::sync(core::cltoken token) {
        if (_owner == nullptr)
            co_return error_t::ebadf;

        co_return co_await checked(_owner->sync_async(token));
    }

    long file::read_ready(void* buffer, u32 length, u64 offset) {
        if (_owner == nullptr)
            return -EBADF;

        auto result =
            _owner->run_io(_owner->read_file_async(_node, buffer, length, offset, {}));
        if (!result)
            return static_cast<long>(error_errno(result.error));

        return static_cast<long>(result.value);
    }

    long file::write_ready(const void* buffer, u32 length, u64 offset) {
        if (_owner == nullptr)
            return -EBADF;

        auto result =
            _owner->run_io(_owner->write_file_async(_node, buffer, length, offset, {}));
        if (!result)
            return static_cast<long>(error_errno(result.error));

        return static_cast<long>(result.value);
    }

    long file::size() const {
        return _node.is_directory() ? 0 : static_cast<long>(_node.size);
    }

    u32 file::block_size() const {
        return _owner != nullptr ? _owner->_volume.cluster_bytes() : 0;
    }

    u64 file::inode() const {
        return _node.identity();
    }

    u32 file::nlink() const {
        return _node.is_directory() ? 2u : 1u;
    }

    fs::file_mode file::mode() const {
        return mount::vfs_mode(_node);
    }

    long file::touch(const fs::file_timestamps& times) {
        if (_owner == nullptr)
            return -EBADF;

        return _owner->touch_node(_node, times);
    }

    core::task<long> file::touch_async(const fs::file_timestamps& times) {
        if (_owner == nullptr)
            co_return -EBADF;

        co_return co_await checked(_owner->touch_node_async(_node, times));
    }

    fs::file_timestamps file::timestamps() const {
        return mount::timestamps_of(_node);
    }

    u64 file::mtime_sec() const {
        return fat_timestamp(_node.write_date, _node.write_time);
    }

    u64 file::mtime_nsec() const {
        return 0;
    }

    long file::chmod(fs::file_permissions permissions) {
        if (_owner == nullptr)
            return -EBADF;

        return _owner->chmod_node(_node, permissions);
    }

    long file::chown(uid_t owner, gid_t group) {
        if (_owner == nullptr)
            return -EBADF;

        return _owner->chown_node(_node, owner, group);
    }

    core::task<long> file::chmod_async(fs::file_permissions permissions) {
        if (_owner == nullptr)
            co_return -EBADF;

        co_return co_await checked(_owner->chmod_node_async(_node, permissions));
    }

    core::task<long> file::chown_async(uid_t owner, gid_t group) {
        if (_owner == nullptr)
            co_return -EBADF;

        co_return co_await checked(_owner->chown_node_async(_node, owner, group));
    }
} // namespace astia::fat
