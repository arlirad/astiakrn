#include <astia/api/errno.h>
#include <astia/log.hpp>
#include <astia/mapping.hpp>

#include "directory.hpp"
#include "fat32.hpp"

namespace astia::fat {
    using logs = astia::log::context<"fat">;

    namespace {
        constexpr u32 max_path_components = 128;
        constexpr u32 max_walk_entries    = 200'000;
        constexpr u64 max_file_bytes      = 0xFFFFFFFFu;
        constexpr u32 max_io_run_bytes    = 64 * 1024;

        u32 text_length(const char* text) {
            u32 length = 0;

            while (text[length] != '\0') {
                ++length;
            }

            return length;
        }

        bool text_equal(const char* left, const char* right) {
            u32 i = 0;

            while (left[i] != '\0' && right[i] != '\0') {
                if (left[i] != right[i])
                    return false;

                ++i;
            }

            return left[i] == right[i];
        }

        node_record directory_node(u32 cluster) {
            node_record node;

            node.dir_cluster   = cluster;
            node.entry_index   = invalid_index;
            node.start_cluster = cluster;
            node.attributes    = attr_directory;
            node.valid         = true;

            return node;
        }

        template <typename T>
        bool task_ok(optional<T> result) {
            return result && result.value != T{};
        }

        /// Releases the mount mutation lock when the coroutine leaves scope.
        struct mutation_guard {
            core::mutex& mutex;
            core::permit permit;

            ~mutation_guard() {
                mutex.unlock(permit);
            }
        };

        void stamp_now(node_record& node) {
            u16 date   = 0;
            u16 time   = 0;
            u8  tenths = 0;

            unix_timestamp(fs::current_timestamps().mtime_sec, date, time, tenths);

            node.write_date    = date;
            node.write_time    = time;
            node.access_date   = date;
            node.create_date   = date;
            node.create_time   = time;
            node.create_tenths = tenths;
        }
    } // namespace

    mount::mount(const char* source) {
        if (source == nullptr)
            return;

        u32 i = 0;

        for (; i + 1 < fs::path_max && source[i] != '\0'; ++i) {
            _source_path[i] = source[i];
        }

        _source_path[i] = '\0';
    }

    mount::~mount() {
        (void) _volume.sync();
    }

    core::task<i64> mount::source_read(void* context, void* buffer, u32 length,
                                       u64 offset, core::cltoken token) {
        auto* self = static_cast<mount*>(context);

        if (self == nullptr || !self->_source || (buffer == nullptr && length != 0))
            co_return static_cast<i64>(-EIO);

        const long size = self->_source->size();

        if (size < 0 || offset > static_cast<u64>(size) ||
            static_cast<u64>(length) > static_cast<u64>(size) - offset)
            co_return static_cast<i64>(-EIO);

        auto result = co_await self->_source->read(
            span<u8>(static_cast<u8*>(buffer), length), offset, token);
        if (!result)
            co_return error_errno(result.error);

        co_return result.value;
    }

    core::task<i64> mount::source_write(void* context, const void* buffer, u32 length,
                                        u64 offset, core::cltoken token) {
        auto* self = static_cast<mount*>(context);

        if (self == nullptr || !self->_source || (buffer == nullptr && length != 0))
            co_return static_cast<i64>(-EIO);

        const long size = self->_source->size();

        if (size < 0 || offset > static_cast<u64>(size) ||
            static_cast<u64>(length) > static_cast<u64>(size) - offset)
            co_return static_cast<i64>(-EIO);

        auto result = co_await self->_source->write(
            span<const u8>(static_cast<const u8*>(buffer), length), offset, token);
        if (!result)
            co_return error_errno(result.error);

        co_return result.value;
    }

    void mount::source_service(void* context) {
        auto* self = static_cast<mount*>(context);

        if (self == nullptr || !self->_source)
            return;

        auto parent = self->_source->parent();
        if (parent)
            parent->service_ready();
    }

    void mount::service_io() {
        source_service(this);
    }

    bool mount::initialize() {
        if (_source_path[0] != '/')
            return false;

        _source = fs::open(_source_path, ASTIA_AIO_O_RDWR);

        bool requested_writable = true;

        if (!_source) {
            _source            = fs::open(_source_path, ASTIA_AIO_O_RDONLY);
            requested_writable = false;
        }

        if (!_source || !_source->mode().is_block_device())
            return false;

        const long source_size = _source->size();
        if (source_size <= 0)
            return false;

        device_io io{};

        io.read         = source_read;
        io.write        = source_write;
        io.service      = source_service;
        io.context      = this;
        io.size         = static_cast<u64>(source_size);
        io.sector_size  = _source->block_size();
        io.max_transfer = _source->max_transfer();

        if (!_volume.open(io, requested_writable))
            return false;

        _writable = _volume.writable();

        u8 sector[sector_size_max]{};

        const u32 root_bytes = _volume.root_directory_bytes();
        const u32 probe      = root_bytes < _volume.bytes_per_sector()
                                   ? root_bytes
                                   : _volume.bytes_per_sector();

        if (!_volume.read_bytes(_volume.root_directory_offset(), sector, probe))
            return false;

        return true;
    }

    core::task<bool> mount::initialize_async() {
        if (_source_path[0] != '/')
            co_return false;

        bool requested_writable = true;

        auto opened = co_await fs::open_path(_source_path, ASTIA_AIO_O_RDWR);

        if (opened && opened.value) {
            _source = opened.value;
        }
        else {
            opened = co_await fs::open_path(_source_path, ASTIA_AIO_O_RDONLY);

            _source = opened && opened.value ? opened.value : mm::shptr<fs::open_file>{};
            requested_writable = false;
        }

        if (!_source || !_source->mode().is_block_device())
            co_return false;

        const long source_size = _source->size();
        if (source_size <= 0)
            co_return false;

        device_io io{};

        io.read         = source_read;
        io.write        = source_write;
        io.service      = source_service;
        io.context      = this;
        io.size         = static_cast<u64>(source_size);
        io.sector_size  = _source->block_size();
        io.max_transfer = _source->max_transfer();

        if (!co_await checked(_volume.open_async(io, requested_writable, {})))
            co_return false;

        _writable = _volume.writable();

        u8 sector[sector_size_max]{};

        const u32 root_bytes = _volume.root_directory_bytes();
        const u32 probe      = root_bytes < _volume.bytes_per_sector()
                                   ? root_bytes
                                   : _volume.bytes_per_sector();

        if (!co_await checked(_volume.read_bytes_async(_volume.root_directory_offset(),
                                                       sector, probe, {})))
            co_return false;

        co_return true;
    }

    bool mount::acquire_cluster(u32 cluster, u32 size) {
        if (!_volume.valid_cluster(cluster))
            return true;

        core::spinlock_guard guard(_open_lock);

        for (auto& slot : _open_clusters) {
            if (slot.count != 0 && slot.cluster == cluster) {
                ++slot.count;

                if (slot.orphan && size > slot.size)
                    slot.size = size;

                return true;
            }
        }

        for (auto& slot : _open_clusters) {
            if (slot.count == 0) {
                slot.cluster      = cluster;
                slot.count        = 1;
                slot.size         = size;
                slot.orphan       = false;
                slot.pending_free = false;

                return true;
            }
        }

        return false;
    }

    void mount::release_cluster(u32 cluster) {
        if (!_volume.valid_cluster(cluster))
            return;

        core::spinlock_guard guard(_open_lock);

        for (auto& slot : _open_clusters) {
            if (slot.count == 0 || slot.cluster != cluster)
                continue;

            --slot.count;

            if (slot.count != 0)
                return;

            if (slot.orphan)
                slot.pending_free = true;
            else
                slot = {};

            return;
        }
    }

    void mount::drop_cluster(u32 cluster) {
        if (!_volume.valid_cluster(cluster))
            return;

        core::spinlock_guard guard(_open_lock);

        for (auto& slot : _open_clusters) {
            if (slot.count == 0 || slot.cluster != cluster)
                continue;

            --slot.count;

            if (slot.count == 0)
                slot = {};

            return;
        }
    }

    bool mount::orphan_cluster(u32 cluster, u32 size) {
        if (!_volume.valid_cluster(cluster))
            return false;

        core::spinlock_guard guard(_open_lock);

        for (auto& slot : _open_clusters) {
            if (slot.count == 0 || slot.cluster != cluster)
                continue;

            slot.orphan = true;

            if (size > slot.size)
                slot.size = size;

            return true;
        }

        return false;
    }

    void mount::note_size(u32 cluster, u32 size) {
        if (!_volume.valid_cluster(cluster))
            return;

        core::spinlock_guard guard(_open_lock);

        for (auto& slot : _open_clusters) {
            if (slot.count == 0 || slot.cluster != cluster)
                continue;

            if (size > slot.size)
                slot.size = size;

            return;
        }
    }

    bool mount::orphan_size(u32 cluster, u32& size) {
        core::spinlock_guard guard(_open_lock);

        for (auto& slot : _open_clusters) {
            if (slot.count != 0 && slot.cluster == cluster && slot.orphan) {
                size = slot.size;

                return true;
            }
        }

        return false;
    }

    bool mount::is_orphan(u32 cluster) {
        if (!_volume.valid_cluster(cluster))
            return false;

        core::spinlock_guard guard(_open_lock);

        for (auto& slot : _open_clusters) {
            if (slot.count != 0 && slot.cluster == cluster && slot.orphan)
                return true;
        }

        return false;
    }

    core::task<long> mount::release_pending_orphans(core::cltoken token) {
        u32 pending[open_cluster_capacity]{};
        u32 count = 0;

        {
            core::spinlock_guard guard(_open_lock);

            for (auto& slot : _open_clusters) {
                if (!slot.pending_free)
                    continue;

                pending[count++] = slot.cluster;
                slot             = {};
            }
        }

        for (u32 i = 0; i < count; ++i) {
            if (!co_await checked(_volume.free_chain_async(pending[i], token)))
                co_return -EIO;
        }

        co_return 0;
    }

    core::task<long> mount::lookup_async(const char* path, node_record& node,
                                         core::cltoken token) const {
        if (path == nullptr || path[0] != '/')
            co_return -EINVAL;

        const u32  length   = text_length(path);
        const bool trailing = length > 1 && path[length - 1] == '/';

        u32 current = _volume.root_cluster();
        u32 stack[max_path_components]{};
        u32 depth = 0;

        node = directory_node(current);

        u32 i = 0;

        while (true) {
            while (i < length && path[i] == '/') {
                ++i;
            }

            if (i >= length)
                break;

            char component[max_name_units + 1]{};
            u32  used = 0;

            while (i < length && path[i] != '/') {
                if (used >= max_name_units)
                    co_return -ENAMETOOLONG;

                component[used++] = path[i++];
            }

            component[used] = '\0';

            if (text_equal(component, "."))
                continue;

            if (text_equal(component, "..")) {
                if (depth > 0)
                    current = stack[--depth];

                node = directory_node(current);

                continue;
            }

            node_record found;

            const long rc = co_await checked(
                directory::find(_volume, current, component, found, token));

            if (rc < 0)
                co_return rc;

            u32 j = i;

            while (j < length && path[j] == '/') {
                ++j;
            }

            const bool last = j >= length;
            if (!last) {
                if (!found.is_directory())
                    co_return -ENOTDIR;

                if (depth >= max_path_components)
                    co_return -ELOOP;

                stack[depth++] = current;
                current        = found.start_cluster;
            }

            node = found;

            if (last)
                break;
        }

        if (trailing && !node.is_directory())
            co_return -ENOTDIR;

        co_return 0;
    }

    core::task<long> mount::resolve_parent_async(const char* path, u32& parent_cluster,
                                                 char* name, u32 capacity,
                                                 core::cltoken token) const {
        if (path == nullptr || path[0] != '/' || name == nullptr || capacity == 0)
            co_return -EINVAL;

        u32 length = text_length(path);

        while (length > 1 && path[length - 1] == '/') {
            --length;
        }

        u32 slash = length;

        while (slash > 0 && path[slash - 1] != '/') {
            --slash;
        }

        const u32 leaf_start  = slash;
        const u32 leaf_length = length - slash;

        if (leaf_length == 0 || leaf_length >= capacity)
            co_return leaf_length == 0 ? -EINVAL : -ENAMETOOLONG;

        for (u32 i = 0; i < leaf_length; ++i) {
            name[i] = path[leaf_start + i];
        }

        name[leaf_length] = '\0';

        if (text_equal(name, ".") || text_equal(name, ".."))
            co_return -EINVAL;

        char parent[fs::path_max]{};

        if (slash == 0) {
            parent[0] = '/';
            parent[1] = '\0';
        }
        else {
            for (u32 i = 0; i < slash; ++i) {
                parent[i] = path[i];
            }

            parent[slash] = '\0';
        }

        node_record directory;

        const long rc = co_await checked(lookup_async(parent, directory, token));

        if (rc < 0)
            co_return rc;

        if (!directory.is_directory())
            co_return -ENOTDIR;

        parent_cluster = directory.start_cluster;

        co_return 0;
    }

    core::task<long> mount::read_node_async(u32 dir_cluster, u32 entry_index,
                                            node_record& node, core::cltoken token) {
        if (entry_index == invalid_index) {
            if (!_volume.valid_cluster(dir_cluster))
                co_return -ENOENT;

            node = directory_node(dir_cluster);

            co_return 0;
        }

        co_return co_await checked(
            directory::read_node(_volume, dir_cluster, entry_index, node, token));
    }

    core::task<bool> mount::refresh_node_async(node_record& node, core::cltoken token) {
        if (!node.valid)
            co_return false;

        if (node.entry_index == invalid_index)
            co_return _volume.valid_cluster(node.start_cluster);

        node_record fresh;

        if (co_await checked(
                read_node_async(node.dir_cluster, node.entry_index, fresh, token)) < 0) {
            u32 size = 0;

            if (is_orphan(node.start_cluster) && orphan_size(node.start_cluster, size)) {
                node.size = size;

                co_return true;
            }

            co_return false;
        }

        node.start_cluster = fresh.start_cluster;
        node.size          = fresh.size;
        node.attributes    = fresh.attributes;
        node.create_tenths = fresh.create_tenths;
        node.create_time   = fresh.create_time;
        node.create_date   = fresh.create_date;
        node.access_date   = fresh.access_date;
        node.write_time    = fresh.write_time;
        node.write_date    = fresh.write_date;

        co_return true;
    }

    core::task<long> mount::write_node_async(const node_record& node,
                                             core::cltoken      token) {
        // An unlinked-but-open file has no directory entry left to update;
        // its metadata lives in the orphan table until the last close.
        if (is_orphan(node.start_cluster))
            co_return 0;

        co_return co_await checked(directory::update(_volume, node, token));
    }

    fs::file_type mount::vfs_type(const node_record& node) {
        return node.is_directory() ? fs::directory_dir : fs::directory_reg;
    }

    fs::file_mode mount::vfs_mode(const node_record& node) {
        const fs::file_permissions permissions =
            node.is_directory() ? (node.read_only() ? fs::file_permissions(0555)
                                                    : fs::file_permissions(0755))
                                : (node.read_only() ? fs::file_permissions(0444)
                                                    : fs::file_permissions(0644));

        return fs::file_mode(vfs_type(node), permissions);
    }

    fs::file_timestamps mount::timestamps_of(const node_record& node) {
        fs::file_timestamps result;

        result.atime_sec = fat_timestamp(node.access_date, 0);
        result.mtime_sec = fat_timestamp(node.write_date, node.write_time);
        result.ctime_sec =
            fat_timestamp(node.create_date, node.create_time, node.create_tenths);

        return result;
    }

    core::task<long> mount::ensure_chain(node_record& node, u64 byte_end,
                                         core::cltoken token) {
        if (byte_end == 0)
            co_return 0;

        const u32 needed = clusters_for(byte_end, _volume.cluster_bytes());

        if (node.start_cluster == 0) {
            u32 first = 0;
            u32 count = 0;

            if (!co_await checked(
                    _volume.allocate_cluster_run_async(0, needed, first, count, token)) ||
                count == 0)
                co_return -ENOSPC;

            node.start_cluster = first;

            u32 current = first + count - 1;
            u32 have    = count;

            while (have < needed) {
                u32 next_first = 0;
                u32 next_count = 0;

                if (!co_await checked(_volume.allocate_cluster_run_async(
                        current + 1, needed - have, next_first, next_count, token)) ||
                    next_count == 0)
                    co_return -ENOSPC;

                if (!co_await checked(
                        _volume.write_fat_async(current, next_first, token))) {
                    (void) co_await checked(_volume.free_chain_async(next_first, token));

                    co_return -ENOSPC;
                }

                current = next_first + next_count - 1;
                have += next_count;
            }

            co_return 0;
        }

        u32 current = node.start_cluster;
        u32 count   = 1;

        while (count < needed) {
            u32 next = 0;

            if (!co_await checked(_volume.next_cluster_async(current, next, token))) {
                u32 first = 0;
                u32 added = 0;

                if (!co_await checked(_volume.allocate_cluster_run_async(
                        current + 1, needed - count, first, added, token)) ||
                    added == 0)
                    co_return -ENOSPC;

                if (!co_await checked(_volume.write_fat_async(current, first, token))) {
                    (void) co_await checked(_volume.free_chain_async(first, token));

                    co_return -ENOSPC;
                }

                current = first + added - 1;
                count += added;
            }
            else {
                current = next;

                ++count;
            }
        }

        co_return 0;
    }

    core::task<bool> mount::zero_range_async(const node_record& node, u64 from, u64 to,
                                             core::cltoken token) {
        if (from >= to)
            co_return true;

        if (node.start_cluster == 0)
            co_return false;

        const u32 cluster_bytes = _volume.cluster_bytes();

        u32 cluster = node.start_cluster;

        if (!co_await checked(_volume.chain_cluster_async(
                cluster, static_cast<u32>(from / cluster_bytes), cluster, token)))
            co_return false;

        u8 zeros[sector_size_max]{};

        u64 position = from;
        u64 within   = from % cluster_bytes;

        while (position < to) {
            u64 span      = cluster_bytes - within;
            u64 remaining = to - position;
            u64 amount    = span < remaining ? span : remaining;

            while (amount > 0) {
                const u32 chunk =
                    amount > sector_size_max ? sector_size_max : static_cast<u32>(amount);

                if (!co_await checked(_volume.write_bytes_async(
                        _volume.cluster_offset(cluster) + within, zeros, chunk, token)))
                    co_return false;

                within += chunk;
                position += chunk;
                amount -= chunk;
            }

            within = 0;

            if (position < to) {
                u32 next = 0;

                if (!co_await checked(_volume.next_cluster_async(cluster, next, token)))
                    co_return false;

                cluster = next;
            }
        }

        co_return true;
    }

    core::task<i64> mount::read_file_async(node_record& node, void* buffer, u32 length,
                                           u64 offset, core::cltoken token) {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return error_t::eio;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        if (!co_await checked(refresh_node_async(node, token)))
            co_return error_t::eio;

        if (node.is_directory())
            co_return -EISDIR;

        if (buffer == nullptr && length != 0)
            co_return -EINVAL;

        if (length == 0 || offset >= node.size)
            co_return static_cast<i64>(0);

        const u64 available = node.size - offset;
        const u32 amount    = available < length ? static_cast<u32>(available) : length;

        const u32 cluster_bytes = _volume.cluster_bytes();

        u32 cluster = node.start_cluster;

        if (!co_await checked(_volume.chain_cluster_async(
                cluster, static_cast<u32>(offset / cluster_bytes), cluster, token)))
            co_return error_t::eio;

        u64 within = offset % cluster_bytes;
        u32 done   = 0;

        while (done < amount) {
            if (token.canceled()) {
                if (done != 0)
                    co_return static_cast<i64>(done);

                co_return error_t::ecanceled;
            }

            const u32 run_start  = done;
            const u64 run_offset = _volume.cluster_offset(cluster) + within;
            u32       run_bytes  = 0;
            u32       next_saved = 0;
            bool      have_next  = false;
            bool      stop       = false;

            while (done < amount) {
                if (token.canceled()) {
                    stop = true;

                    break;
                }

                const u32 span  = cluster_bytes - static_cast<u32>(within);
                const u32 chunk = span < amount - done ? span : amount - done;

                run_bytes += chunk;
                done += chunk;
                within += chunk;

                if (done >= amount)
                    break;

                u32 next = 0;

                if (!co_await checked(_volume.next_cluster_async(cluster, next, token)))
                    co_return error_t::eio;

                if (next != cluster + 1 || run_bytes >= max_io_run_bytes) {
                    next_saved = next;
                    have_next  = true;

                    break;
                }

                cluster = next;
                within  = 0;
            }

            if (run_bytes != 0 && !co_await checked(_volume.read_bytes_async(
                                      run_offset, static_cast<u8*>(buffer) + run_start,
                                      run_bytes, stop ? core::cltoken{} : token)))
                co_return error_t::eio;

            if (stop)
                break;

            if (done < amount) {
                if (!have_next)
                    co_return error_t::eio;

                cluster = next_saved;
                within  = 0;
            }
        }

        co_return static_cast<i64>(done);
    }

    core::task<i64> mount::write_locked(node_record& node, const void* buffer, u32 length,
                                        u64 offset, core::cltoken token) {
        if (node.is_directory())
            co_return -EISDIR;

        if (!_writable)
            co_return -EROFS;

        if (buffer == nullptr && length != 0)
            co_return -EINVAL;

        if (length == 0)
            co_return static_cast<i64>(0);

        if (offset >= max_file_bytes)
            co_return -EFBIG;

        u64 end = offset + length;
        if (end > max_file_bytes)
            end = max_file_bytes;

        const u32 amount = static_cast<u32>(end - offset);
        if (amount == 0)
            co_return static_cast<i64>(0);

        if (offset > node.size) {
            if (co_await checked(ensure_chain(node, offset, token)) < 0)
                co_return -ENOSPC;

            if (!co_await checked(zero_range_async(node, node.size, offset, token)))
                co_return -EIO;
        }

        const bool was_empty = node.start_cluster == 0;

        if (co_await checked(ensure_chain(node, offset + amount, token)) < 0)
            co_return -ENOSPC;

        // Publish a freshly allocated first cluster before writing data, so
        // a later failure leaves a reachable chain instead of an orphan.
        if (was_empty && node.entry_index != invalid_index) {
            if (co_await checked(write_node_async(node, token)) < 0)
                co_return -EIO;
        }

        if (was_empty)
            (void) acquire_cluster(node.start_cluster, node.size);

        const u32 cluster_bytes = _volume.cluster_bytes();

        u32 cluster = node.start_cluster;

        if (!co_await checked(_volume.chain_cluster_async(
                cluster, static_cast<u32>(offset / cluster_bytes), cluster, token)))
            co_return -EIO;

        u64 within = offset % cluster_bytes;
        u32 done   = 0;

        while (done < amount) {
            if (token.canceled()) {
                if (done != 0)
                    break;

                co_return error_t::ecanceled;
            }

            const u32 run_start  = done;
            const u64 run_offset = _volume.cluster_offset(cluster) + within;
            u32       run_bytes  = 0;
            u32       next_saved = 0;
            bool      have_next  = false;
            bool      stop       = false;

            while (done < amount) {
                if (token.canceled()) {
                    stop = true;

                    break;
                }

                const u32 span  = cluster_bytes - static_cast<u32>(within);
                const u32 chunk = span < amount - done ? span : amount - done;

                run_bytes += chunk;
                done += chunk;
                within += chunk;

                if (done >= amount)
                    break;

                u32 next = 0;

                if (!co_await checked(_volume.next_cluster_async(cluster, next, token)))
                    co_return -EIO;

                if (next != cluster + 1 || run_bytes >= max_io_run_bytes) {
                    next_saved = next;
                    have_next  = true;

                    break;
                }

                cluster = next;
                within  = 0;
            }

            if (run_bytes != 0 &&
                !co_await checked(_volume.write_bytes_async(
                    run_offset, static_cast<const u8*>(buffer) + run_start, run_bytes,
                    stop ? core::cltoken{} : token)))
                co_return -EIO;

            if (stop)
                break;

            if (done < amount) {
                if (!have_next)
                    co_return -EIO;

                cluster = next_saved;
                within  = 0;
            }
        }

        const u64 written_end = offset + done;

        if (written_end > node.size)
            node.size = static_cast<u32>(written_end);

        stamp_now(node);

        if (node.entry_index != invalid_index) {
            if (co_await checked(write_node_async(node, token)) < 0)
                co_return -EIO;
        }

        note_size(node.start_cluster, node.size);

        co_return static_cast<i64>(done);
    }

    core::task<i64> mount::write_file_async(node_record& node, const void* buffer,
                                            u32 length, u64 offset, core::cltoken token) {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return error_t::eio;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        if (!co_await checked(refresh_node_async(node, token)))
            co_return error_t::eio;

        co_return co_await checked(write_locked(node, buffer, length, offset, token));
    }

    core::task<long> mount::truncate_locked(node_record& node, u64 length,
                                            core::cltoken token) {
        if (node.is_directory())
            co_return -EISDIR;

        if (!_writable)
            co_return -EROFS;

        if (length > max_file_bytes)
            length = max_file_bytes;

        if (length == node.size)
            co_return 0;

        const u32 previous_cluster = node.start_cluster;

        if (length < node.size) {
            // Publish the shorter file first: a crash then leaves surplus
            // clusters allocated (fsck reclaims them) instead of a directory
            // entry pointing at freed blocks.
            node.size = static_cast<u32>(length);

            if (length == 0) {
                const u32 old = node.start_cluster;

                node.start_cluster = 0;

                stamp_now(node);

                if (node.entry_index != invalid_index) {
                    if (co_await checked(write_node_async(node, token)) < 0)
                        co_return -EIO;
                }

                if (old != 0 && !co_await checked(_volume.free_chain_async(old, token)))
                    co_return -EIO;
            }
            else {
                stamp_now(node);

                if (node.entry_index != invalid_index) {
                    if (co_await checked(write_node_async(node, token)) < 0)
                        co_return -EIO;
                }

                const u32 keep = clusters_for(length, _volume.cluster_bytes());

                u32 current = node.start_cluster;

                if (!co_await checked(
                        _volume.chain_cluster_async(current, keep - 1, current, token)))
                    co_return -EIO;

                u32 next = 0;

                if (co_await checked(_volume.next_cluster_async(current, next, token))) {
                    if (!co_await checked(
                            _volume.write_fat_async(current, _volume.eoc_value(), token)))
                        co_return -EIO;

                    if (!co_await checked(_volume.free_chain_async(next, token)))
                        co_return -EIO;
                }
            }
        }
        else {
            if (length == 0)
                co_return 0;

            if (co_await checked(ensure_chain(node, length, token)) < 0)
                co_return -ENOSPC;

            if (!co_await checked(zero_range_async(node, node.size, length, token)))
                co_return -EIO;

            node.size = static_cast<u32>(length);

            stamp_now(node);

            if (node.entry_index != invalid_index) {
                if (co_await checked(write_node_async(node, token)) < 0)
                    co_return -EIO;
            }
        }

        if (previous_cluster != node.start_cluster) {
            // The open table follows the chain: a handle that grew from
            // empty (or shrank to empty) is accounted under the new cluster.
            drop_cluster(previous_cluster);
            (void) acquire_cluster(node.start_cluster, node.size);
        }
        else {
            note_size(node.start_cluster, node.size);
        }

        co_return 0;
    }

    core::task<i64> mount::truncate_file_async(node_record& node, u64 length,
                                               core::cltoken token) {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return error_t::eio;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        if (!co_await checked(refresh_node_async(node, token)))
            co_return error_t::eio;

        const long result = co_await checked(truncate_locked(node, length, token));

        co_return result == 0 ? static_cast<i64>(node.size) : static_cast<i64>(result);
    }

    core::task<i64> mount::sync_async(core::cltoken token) {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return error_t::eio;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        (void) co_await checked(release_pending_orphans(token));

        if (!co_await checked(_volume.update_fsinfo_async(token)))
            co_return -EIO;

        co_return static_cast<i64>(0);
    }

    core::task<long> mount::chmod_node_async(node_record&         node,
                                             fs::file_permissions permissions) {
        if (node.entry_index == invalid_index)
            co_return 0;

        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        if ((permissions.raw() & 0200) != 0)
            node.attributes = static_cast<u8>(node.attributes & ~attr_read_only);
        else
            node.attributes = static_cast<u8>(node.attributes | attr_read_only);

        co_return co_await checked(write_node_async(node, {}));
    }

    long mount::chmod_node(node_record& node, fs::file_permissions permissions) {
        auto result = run_io(chmod_node_async(node, permissions));

        return result ? result.value : error_errno(result.error);
    }

    core::task<long> mount::chown_node_async(node_record& node, uid_t uid, gid_t gid) {
        (void) node;
        (void) uid;
        (void) gid;

        // FAT records no owner; the metadata call succeeds as a no-op.
        co_return 0;
    }

    core::task<long> mount::touch_node_async(node_record&               node,
                                             const fs::file_timestamps& times) {
        if (node.entry_index == invalid_index)
            co_return 0;

        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        u16 date   = 0;
        u16 time   = 0;
        u8  tenths = 0;

        unix_timestamp(times.mtime_sec, date, time, tenths);

        node.write_date = date;
        node.write_time = time;

        unix_timestamp(times.atime_sec, date, time, tenths);

        node.access_date = date;

        unix_timestamp(times.ctime_sec, date, time, tenths);

        node.create_date   = date;
        node.create_time   = time;
        node.create_tenths = tenths;

        co_return co_await checked(write_node_async(node, {}));
    }

    long mount::touch_node(node_record& node, const fs::file_timestamps& times) {
        auto result = run_io(touch_node_async(node, times));

        return result ? result.value : error_errno(result.error);
    }

    long mount::chown_node(node_record& node, uid_t uid, gid_t gid) {
        auto result = run_io(chown_node_async(node, uid, gid));

        return result ? result.value : error_errno(result.error);
    }

    core::task<mm::shptr<fs::open_file>>
    mount::open_impl(const char* path, u32 flags, u64 expected, bool verified,
                     const fs::creation_attributes* attributes, long* error,
                     core::cltoken token) {
        if (path == nullptr || path[0] != '/')
            co_return mm::shptr<fs::open_file>{};

        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return mm::shptr<fs::open_file>{};

        mutation_guard guard{_mutation_lock, lock_permit.value};

        node_record node;

        const long found = co_await checked(lookup_async(path, node, token));

        if (found == 0) {
            if ((flags & ASTIA_AIO_O_CREAT) != 0 && (flags & ASTIA_AIO_O_EXCL) != 0) {
                if (error != nullptr)
                    *error = -EEXIST;

                co_return mm::shptr<fs::open_file>{};
            }

            if (verified && expected != 0 && node.identity() != expected) {
                if (error != nullptr)
                    *error = -EAGAIN;

                co_return mm::shptr<fs::open_file>{};
            }

            if ((flags & ASTIA_AIO_O_DIRECTORY) != 0 && !node.is_directory()) {
                if (error != nullptr)
                    *error = -ENOTDIR;

                co_return mm::shptr<fs::open_file>{};
            }

            if (node.is_directory() &&
                (flags & (ASTIA_AIO_O_WRONLY | ASTIA_AIO_O_RDWR | ASTIA_AIO_O_TRUNC |
                          ASTIA_AIO_O_CREAT | ASTIA_AIO_O_APPEND)) != 0) {
                if (error != nullptr)
                    *error = -EISDIR;

                co_return mm::shptr<fs::open_file>{};
            }

            if ((flags & ASTIA_AIO_O_TRUNC) != 0 &&
                (flags & (ASTIA_AIO_O_WRONLY | ASTIA_AIO_O_RDWR)) != 0 &&
                !node.is_directory()) {
                if (!_writable) {
                    if (error != nullptr)
                        *error = -EROFS;

                    co_return mm::shptr<fs::open_file>{};
                }

                const long truncated = co_await checked(truncate_locked(node, 0, {}));
                if (truncated < 0) {
                    if (error != nullptr)
                        *error = truncated;

                    co_return mm::shptr<fs::open_file>{};
                }
            }

            auto handle = file::create(this, node);
            if (!handle)
                co_return mm::shptr<fs::open_file>{};

            co_return mm::share<fs::open_file>(handle, flags);
        }

        if (found != -ENOENT)
            co_return mm::shptr<fs::open_file>{};

        if ((flags & ASTIA_AIO_O_CREAT) == 0) {
            if (!_writable && error != nullptr)
                *error = -EROFS;

            co_return mm::shptr<fs::open_file>{};
        }

        if (!_writable) {
            if (error != nullptr)
                *error = -EROFS;

            co_return mm::shptr<fs::open_file>{};
        }

        if ((flags & ASTIA_AIO_O_DIRECTORY) != 0) {
            if (error != nullptr)
                *error = -EINVAL;

            co_return mm::shptr<fs::open_file>{};
        }

        u32  parent_cluster = 0;
        char leaf[max_name_units + 1]{};

        if (co_await checked(
                resolve_parent_async(path, parent_cluster, leaf, sizeof leaf, {})) < 0) {
            if (error != nullptr)
                *error = -ENOENT;

            co_return mm::shptr<fs::open_file>{};
        }

        node_record existing;

        if (co_await checked(
                directory::find(_volume, parent_cluster, leaf, existing, {})) == 0) {
            if (error != nullptr)
                *error = -EEXIST;

            co_return mm::shptr<fs::open_file>{};
        }

        u8 attributes_byte = attr_archive;

        if (attributes != nullptr &&
            !attributes->permissions.owner_allows(fs::permission_bits::write))
            attributes_byte |= attr_read_only;

        node_record created;

        const long added = co_await checked(directory::add(
            _volume, parent_cluster, leaf, attributes_byte, 0, 0, created, {}));

        if (added < 0) {
            if (error != nullptr)
                *error = added;

            co_return mm::shptr<fs::open_file>{};
        }

        auto handle = file::create(this, created);
        if (!handle) {
            if (error != nullptr)
                *error = -ENOMEM;

            co_return mm::shptr<fs::open_file>{};
        }

        co_return mm::share<fs::open_file>(handle, flags);
    }

    core::task<mm::shptr<fs::open_file>> mount::open(const char* path, u32 flags,
                                                     long* error, core::cltoken token) {
        co_return co_await checked(
            open_impl(path, flags, 0, false, nullptr, error, token));
    }

    core::task<mm::shptr<fs::open_file>> mount::open_verified(const char* path, u32 flags,
                                                              u64 inode, long* error,
                                                              core::cltoken token) {
        co_return co_await checked(
            open_impl(path, flags, inode, true, nullptr, error, token));
    }

    core::task<mm::shptr<fs::open_file>>
    mount::open_creating(const char* path, u32 flags,
                         const fs::creation_attributes& attributes, long* error,
                         core::cltoken token) {
        co_return co_await checked(
            open_impl(path, flags, 0, false, &attributes, error, token));
    }

    core::task<mm::shptr<fs::open_file>>
    mount::open_creating_verified(const char* path, u32 flags, u64 inode,
                                  const fs::creation_attributes& attributes, long* error,
                                  core::cltoken token) {
        co_return co_await checked(
            open_impl(path, flags, inode, true, &attributes, error, token));
    }

    mm::shptr<fs::open_file> mount::open_sync(const char* path, u32 flags, long* error) {
        auto result = run_io(open_impl(path, flags, 0, false, nullptr, error, {}));

        return result ? result.value : mm::shptr<fs::open_file>{};
    }

    core::task<long> mount::read_directory_at_async(const node_record& node, u64 index,
                                                    char* name, u32 capacity,
                                                    fs::file_type* type, u64* inode,
                                                    core::cltoken token) {
        if (!node.is_directory())
            co_return -ENOTDIR;

        if (name == nullptr || capacity == 0 || type == nullptr)
            co_return -EINVAL;

        if (index < 2) {
            const char* text = index == 0 ? "." : "..";

            const u32 length = index == 0 ? 1u : 2u;

            if (length + 1 > capacity)
                co_return -ENAMETOOLONG;

            for (u32 i = 0; i < length; ++i) {
                name[i] = text[i];
            }

            name[length] = '\0';
            *type        = fs::directory_dir;

            u32 parent = node.start_cluster;

            if (index == 1 && node.start_cluster != _volume.root_cluster()) {
                node_record parent_node;

                if (co_await checked(directory::read_node(_volume, node.start_cluster, 1,
                                                          parent_node, token)) < 0)
                    co_return -EIO;

                parent = parent_node.start_cluster != 0 ? parent_node.start_cluster
                                                        : _volume.root_cluster();
            }

            if (inode != nullptr)
                *inode = (static_cast<u64>(parent) << 32) | invalid_index;

            co_return 1;
        }

        u64        identity = 0;
        const long result =
            co_await checked(directory::read_at(_volume, node.start_cluster, index - 2,
                                                name, capacity, *type, identity, token));

        if (result == 1 && inode != nullptr)
            *inode = identity;

        co_return result;
    }

    core::task<long> mount::read_directory(const char* path, u64 index, char* name,
                                           u32 capacity, fs::file_type* type, u64* inode,
                                           core::cltoken token) {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        node_record node;

        if (co_await checked(lookup_async(path, node, token)) < 0)
            co_return -ENOENT;

        co_return co_await checked(
            read_directory_at_async(node, index, name, capacity, type, inode, token));
    }

    core::task<long> mount::read_directory_node(u64 inode, u64 index, char* name,
                                                u32 capacity, fs::file_type* type,
                                                u64* out_inode, core::cltoken token) {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        const u32 cluster = static_cast<u32>(inode >> 32);

        node_record node = directory_node(cluster);

        co_return co_await checked(
            read_directory_at_async(node, index, name, capacity, type, out_inode, token));
    }

    long mount::read_directory_sync(const char* path, u64 index, char* name, u32 capacity,
                                    fs::file_type* type, u64* inode) {
        auto result = run_io(read_directory(path, index, name, capacity, type, inode));

        return result ? result.value : error_errno(result.error);
    }

    core::task<fs::file_type> mount::node_type(const char*   path,
                                               core::cltoken token) const {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return fs::directory_unknown;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        node_record node;

        if (co_await checked(lookup_async(path, node, token)) < 0)
            co_return fs::directory_unknown;

        co_return vfs_type(node);
    }

    core::task<long> mount::node_info(const char* path, fs::node_metadata& info,
                                      core::cltoken token) const {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        node_record node;

        if (co_await checked(lookup_async(path, node, token)) < 0)
            co_return -ENOENT;

        info.type       = vfs_type(node);
        info.mode       = vfs_mode(node);
        info.inode      = node.identity();
        info.device     = device();
        info.nlink      = node.is_directory() ? 2 : 1;
        info.uid        = uid_t(0);
        info.gid        = gid_t(0);
        info.timestamps = timestamps_of(node);

        co_return 0;
    }

    core::task<long> mount::read_symlink(const char* path, char* buffer, u32 capacity,
                                         core::cltoken token) const {
        (void) path;
        (void) buffer;
        (void) capacity;
        (void) token;

        // FAT has no symbolic links.
        co_return -EINVAL;
    }

    core::task<fs::file_mode> mount::node_mode_async(const char* path,
                                                     core::cltoken) const {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return fs::file_mode{};

        mutation_guard guard{_mutation_lock, lock_permit.value};

        node_record node;

        if (co_await checked(lookup_async(path, node, {})) < 0)
            co_return fs::file_mode{};

        co_return vfs_mode(node);
    }

    core::task<u64> mount::node_inode_async(const char* path, core::cltoken) const {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return 0;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        node_record node;

        if (co_await checked(lookup_async(path, node, {})) < 0)
            co_return 0;

        co_return node.identity();
    }

    core::task<fs::file_timestamps> mount::node_timestamps_async(const char* path,
                                                                 core::cltoken) const {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return fs::file_timestamps{};

        mutation_guard guard{_mutation_lock, lock_permit.value};

        node_record node;

        if (co_await checked(lookup_async(path, node, {})) < 0)
            co_return fs::file_timestamps{};

        co_return timestamps_of(node);
    }

    fs::file_mode mount::node_mode(const char* path) const {
        auto result = run_io(node_mode_async(path, {}));

        return result ? result.value : fs::file_mode{};
    }

    u64 mount::node_inode(const char* path) const {
        auto result = run_io(node_inode_async(path, {}));

        return result ? result.value : 0;
    }

    uid_t mount::node_uid(const char*) const {
        return uid_t(0);
    }

    gid_t mount::node_gid(const char*) const {
        return gid_t(0);
    }

    fs::file_timestamps mount::node_timestamps(const char* path) const {
        auto result = run_io(node_timestamps_async(path, {}));

        return result ? result.value : fs::file_timestamps{};
    }

    core::task<long> mount::node_path_async(u64 inode, char* buffer, u32 capacity,
                                            core::cltoken token) const {
        if (buffer == nullptr || capacity < 2)
            co_return -EINVAL;

        const u32 target_cluster = static_cast<u32>(inode >> 32);
        const u32 target_index   = static_cast<u32>(inode);

        buffer[0] = '/';
        buffer[1] = '\0';

        u32 used = 1;

        if (target_cluster == _volume.root_cluster() && target_index == invalid_index)
            co_return 0;

        struct frame {
            u32 cluster;
            u64 next;
            u32 path_used;
        };

        frame stack[max_path_components]{};

        u32 depth   = 0;
        u64 visited = 0;

        stack[depth++] = frame{_volume.root_cluster(), 0, used};

        while (depth > 0) {
            frame& current = stack[depth - 1];

            char          name[max_name_units * 4 + 1]{};
            fs::file_type type = fs::directory_unknown;

            u64 identity = 0;

            const long result = co_await checked(
                directory::read_at(_volume, current.cluster, current.next, name,
                                   sizeof name, type, identity, token));

            if (result < 0)
                co_return result;

            if (result == 0) {
                used         = current.path_used;
                buffer[used] = '\0';

                --depth;

                continue;
            }

            ++current.next;
            ++visited;

            if (visited > max_walk_entries)
                co_return -ENOENT;

            if (identity == inode) {
                const u32 name_length = text_length(name);

                if (used + 1 + name_length + 1 > capacity)
                    co_return -ENAMETOOLONG;

                buffer[used++] = '/';

                for (u32 i = 0; i < name_length; ++i) {
                    buffer[used++] = name[i];
                }

                buffer[used] = '\0';

                co_return 0;
            }

            if (type != fs::directory_dir || depth >= max_path_components)
                continue;

            const u32 child       = static_cast<u32>(identity >> 32);
            const u32 name_length = text_length(name);

            if (used + 1 + name_length + 1 > capacity)
                co_return -ENAMETOOLONG;

            const u32 child_path = used;

            buffer[used++] = '/';

            for (u32 i = 0; i < name_length; ++i) {
                buffer[used++] = name[i];
            }

            buffer[used] = '\0';

            stack[depth++] = frame{child, 0, child_path};
        }

        co_return -ENOENT;
    }

    long mount::node_path(u64 inode, char* buffer, u32 capacity) const {
        auto result = run_io(node_path_async(inode, buffer, capacity, {}));

        return result ? result.value : error_errno(result.error);
    }

    core::task<long> mount::mkdir_impl(const char*                    path,
                                       const fs::creation_attributes& attributes,
                                       core::cltoken                  token) {
        (void) attributes;

        if (path == nullptr || path[0] != '/')
            co_return -EINVAL;

        (void) co_await checked(release_pending_orphans(token));

        const u32 length    = text_length(path);
        bool      root_only = true;

        for (u32 i = 1; i < length; ++i) {
            if (path[i] != '/')
                root_only = false;
        }

        if (root_only)
            co_return -EEXIST;

        u32  parent_cluster = 0;
        char name[max_name_units + 1]{};

        const long resolved = co_await checked(
            resolve_parent_async(path, parent_cluster, name, sizeof name, token));

        if (resolved < 0)
            co_return resolved;

        node_record existing;

        if (co_await checked(
                directory::find(_volume, parent_cluster, name, existing, token)) == 0)
            co_return -EEXIST;

        u32 cluster = 0;

        if (!co_await checked(_volume.allocate_cluster_async(0, cluster, token)))
            co_return -ENOSPC;

        if (co_await checked(
                directory::initialize(_volume, cluster, parent_cluster, token)) < 0) {
            (void) co_await checked(_volume.free_chain_async(cluster, token));

            co_return -EIO;
        }

        node_record created;

        if (co_await checked(directory::add(_volume, parent_cluster, name, attr_directory,
                                            cluster, 0, created, token)) < 0) {
            (void) co_await checked(_volume.free_chain_async(cluster, token));

            co_return -EIO;
        }

        co_return 0;
    }

    core::task<long> mount::mkdir(const char*                    path,
                                  const fs::creation_attributes& attributes,
                                  core::cltoken                  token) {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        co_return co_await checked(mkdir_impl(path, attributes, token));
    }

    long mount::mkdir_sync(const char* path, const fs::creation_attributes& attributes) {
        auto result = run_io(mkdir(path, attributes));

        return result ? result.value : error_errno(result.error);
    }

    core::task<long> mount::unlink_impl(const char* path, bool directory, u64 expected,
                                        bool verified, core::cltoken token) {
        (void) co_await checked(release_pending_orphans(token));

        node_record node;

        const long found = co_await checked(lookup_async(path, node, token));

        if (found < 0)
            co_return found;

        if (verified && expected != 0 && node.identity() != expected)
            co_return -EAGAIN;

        if (directory && !node.is_directory())
            co_return -ENOTDIR;

        if (!directory && node.is_directory())
            co_return -EISDIR;

        if (node.is_directory()) {
            if (node.start_cluster == _volume.root_cluster())
                co_return -EBUSY;

            if (!co_await checked(directory::empty(_volume, node.start_cluster, token)))
                co_return -ENOTEMPTY;
        }

        if (co_await checked(directory::remove(_volume, node.dir_cluster,
                                               node.entry_index, token)) < 0)
            co_return -EIO;

        if (_volume.valid_cluster(node.start_cluster)) {
            // Keep the chain alive while a descriptor still reads it; the
            // last close queues it for release.
            const bool kept = orphan_cluster(node.start_cluster, node.size);

            if (!kept &&
                !co_await checked(_volume.free_chain_async(node.start_cluster, token)))
                co_return -EIO;
        }

        co_return 0;
    }

    core::task<long> mount::unlink(const char* path, bool directory,
                                   core::cltoken token) {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        co_return co_await checked(unlink_impl(path, directory, 0, false, token));
    }

    core::task<long> mount::unlink_verified(const char* path, bool directory, u64 inode,
                                            core::cltoken token) {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        co_return co_await checked(unlink_impl(path, directory, inode, true, token));
    }

    long mount::unlink_sync(const char* path, bool directory) {
        auto result = run_io(unlink(path, directory));

        return result ? result.value : error_errno(result.error);
    }

    core::task<bool> mount::descends_from_async(u32 ancestor, u32 node,
                                                core::cltoken token) const {
        u32 current = node;

        for (u32 depth = 0; depth < 256; ++depth) {
            if (current == ancestor)
                co_return true;

            if (current == _volume.root_cluster())
                co_return false;

            node_record parent;

            if (co_await checked(
                    directory::read_node(_volume, current, 1, parent, token)) < 0)
                co_return false;

            if (parent.start_cluster == 0 || parent.start_cluster == current)
                co_return false;

            current = parent.start_cluster;
        }

        co_return false;
    }

    core::task<long> mount::rename_impl(const char* old_path, const char* new_path,
                                        u64 expected, bool verified,
                                        core::cltoken token) {
        (void) co_await checked(release_pending_orphans(token));

        node_record source;

        long result = co_await checked(lookup_async(old_path, source, token));

        if (result < 0)
            co_return result;

        if (verified && expected != 0 && source.identity() != expected)
            co_return -EAGAIN;

        if (source.entry_index == invalid_index)
            co_return -EBUSY;

        if (text_equal(old_path, new_path))
            co_return 0;

        u32  new_parent = 0;
        char new_name[max_name_units + 1]{};

        result = co_await checked(
            resolve_parent_async(new_path, new_parent, new_name, sizeof new_name, token));

        if (result < 0)
            co_return result;

        node_record target;

        const bool target_exists =
            co_await checked(lookup_async(new_path, target, token)) == 0;

        if (target_exists && target.identity() == source.identity())
            co_return 0;

        if (source.is_directory()) {
            if (new_parent == source.start_cluster)
                co_return -EINVAL;

            if (co_await checked(
                    descends_from_async(source.start_cluster, new_parent, token)))
                co_return -EINVAL;
        }

        if (target_exists) {
            if (source.is_directory() != target.is_directory())
                co_return source.is_directory() ? -ENOTDIR : -EISDIR;

            if (target.is_directory()) {
                if (target.start_cluster == _volume.root_cluster())
                    co_return -EBUSY;

                if (!co_await checked(
                        directory::empty(_volume, target.start_cluster, token)))
                    co_return -ENOTEMPTY;
            }

            if (co_await checked(directory::remove(_volume, target.dir_cluster,
                                                   target.entry_index, token)) < 0)
                co_return -EIO;

            if (_volume.valid_cluster(target.start_cluster) &&
                !co_await checked(_volume.free_chain_async(target.start_cluster, token)))
                co_return -EIO;
        }

        node_record added;

        result = co_await checked(directory::add(_volume, new_parent, new_name,
                                                 source.attributes, source.start_cluster,
                                                 source.size, added, token));

        if (result < 0)
            co_return result;

        added.create_tenths = source.create_tenths;
        added.create_time   = source.create_time;
        added.create_date   = source.create_date;
        added.access_date   = source.access_date;
        added.write_time    = source.write_time;
        added.write_date    = source.write_date;

        (void) co_await checked(directory::update(_volume, added, token));

        if (co_await checked(directory::remove(_volume, source.dir_cluster,
                                               source.entry_index, token)) < 0) {
            (void) co_await checked(
                directory::remove(_volume, new_parent, added.entry_index, token));

            co_return -EIO;
        }

        if (source.is_directory()) {
            node_record dotdot;

            if (co_await checked(directory::read_node(_volume, source.start_cluster, 1,
                                                      dotdot, token)) < 0)
                co_return -EIO;

            dotdot.start_cluster = new_parent;

            if (co_await checked(directory::update(_volume, dotdot, token)) < 0)
                co_return -EIO;
        }

        co_return 0;
    }

    core::task<long> mount::rename(const char* old_path, const char* new_path,
                                   core::cltoken token) {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        co_return co_await checked(rename_impl(old_path, new_path, 0, false, token));
    }

    core::task<long> mount::rename_verified(const char* old_path, const char* new_path,
                                            u64 inode, core::cltoken token) {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        co_return co_await checked(rename_impl(old_path, new_path, inode, true, token));
    }

    long mount::rename_sync(const char* old_path, const char* new_path) {
        auto result = run_io(rename(old_path, new_path));

        return result ? result.value : error_errno(result.error);
    }

    core::task<long> mount::chmod_impl(const char* path, u64 expected, bool verified,
                                       fs::file_permissions permissions,
                                       core::cltoken        token) {
        node_record node;

        const long found = co_await checked(lookup_async(path, node, token));

        if (found < 0)
            co_return found;

        if (verified && expected != 0 && node.identity() != expected)
            co_return -EAGAIN;

        if (node.entry_index == invalid_index)
            co_return 0;

        if ((permissions.raw() & 0200) != 0)
            node.attributes = static_cast<u8>(node.attributes & ~attr_read_only);
        else
            node.attributes = static_cast<u8>(node.attributes | attr_read_only);

        co_return co_await checked(write_node_async(node, token));
    }

    core::task<long> mount::chmod(const char* path, fs::file_permissions permissions,
                                  core::cltoken token) {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        co_return co_await checked(chmod_impl(path, 0, false, permissions, token));
    }

    core::task<long> mount::chown_impl(const char* path, u64 expected, bool verified,
                                       uid_t uid, gid_t gid, core::cltoken token) {
        (void) uid;
        (void) gid;

        node_record node;

        const long found = co_await checked(lookup_async(path, node, token));

        if (found < 0)
            co_return found;

        if (verified && expected != 0 && node.identity() != expected)
            co_return -EAGAIN;

        co_return 0;
    }

    core::task<long> mount::chown(const char* path, uid_t uid, gid_t gid,
                                  core::cltoken token) {
        auto lock_permit = co_await _mutation_lock.lock();
        if (!lock_permit)
            co_return -EIO;

        mutation_guard guard{_mutation_lock, lock_permit.value};

        co_return co_await checked(chown_impl(path, 0, false, uid, gid, token));
    }

    filesystem& type() {
        static filesystem instance;

        return instance;
    }

    fs::mount* filesystem::mount(const char* source) const {
        if (source == nullptr || source[0] != '/')
            return nullptr;

        auto* instance = new fat::mount(source);

        if (instance == nullptr || !instance->initialize()) {
            delete instance;

            return nullptr;
        }

        return instance;
    }

    core::task<fs::mount*> filesystem::mount_async(const char* source) const {
        if (source == nullptr || source[0] != '/')
            co_return nullptr;

        auto* instance = new fat::mount(source);
        if (instance == nullptr)
            co_return nullptr;

        if (!co_await checked(instance->initialize_async())) {
            delete instance;

            co_return nullptr;
        }

        co_return instance;
    }
} // namespace astia::fat
