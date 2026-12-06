#include "dir.hpp"

#include <astia/api/errno.h>

#include "task_result.hpp"

#if !defined(ASTIA_HOST_TEST)
#include <astia/log.hpp>
#endif

#include "extent.hpp"
#include "hash.hpp"

namespace astia::ext4 {
#if !defined(ASTIA_HOST_TEST)
    using logs = astia::log::context<"ext4">;
#endif

    namespace {
        constexpr u8  dirent_checksum_type = 0xDE;
        constexpr u32 dirent_tail_size     = 12;

        constexpr u32 dx_root_info_offset  = 0x18;
        constexpr u32 dx_root_count_offset = 0x20;
        constexpr u32 dx_node_count_offset = 0x08;
        constexpr u32 dx_header_size       = 8;
        constexpr u32 dx_entry_size        = 8;
        constexpr u32 dx_tail_size         = 8;
        constexpr u32 dx_block_mask        = 0x0FFFFFFFu;
        constexpr u8  dx_max_frames        = 4;
        constexpr u32 dx_max_map_entries   = 512;

#if defined(ASTIA_EXT4_TEST_HOOKS)
        u64 indexed_lookup_hits = 0;
#endif

        u32 round_up4(u32 value) {
            return (value + 3) & ~u32{3};
        }

        u32 usable_bytes(const volume& v) {
            return v.metadata_csum() ? v.block_size() - dirent_tail_size : v.block_size();
        }

        bool is_indexed(const inode_record& dir) {
            return (dir.flags() & inode_index) != 0;
        }

        bool is_index_block(const u8* block, u32 block_size) {
            return load32(block) == 0 && load16(block + 4) == block_size &&
                   block[6] == 0 && block[7] == 0;
        }

        bool measure_name(const char* name, u8& length) {
            if (name == nullptr)
                return false;

            u32 index = 0;

            while (name[index] != '\0') {
                if (index >= 255 || name[index] == '/')
                    return false;

                ++index;
            }

            if (index == 0)
                return false;

            length = static_cast<u8>(index);

            return true;
        }

        bool name_matches(const u8* name, u8 length, const char* wanted,
                          u8 wanted_length) {
            if (length != wanted_length)
                return false;

            for (u8 i = 0; i < length; ++i) {
                if (name[i] != static_cast<u8>(wanted[i]))
                    return false;
            }

            return true;
        }

        bool name_is_self(const dirent_view& entry) {
            return entry.name_len == 1 && entry.name[0] == '.';
        }

        bool name_is_parent(const dirent_view& entry) {
            return entry.name_len == 2 && entry.name[0] == '.' && entry.name[1] == '.';
        }

        void clear_bytes(u8* block, u32 length) {
            for (u32 i = 0; i < length; ++i) {
                block[i] = 0;
            }
        }

        void store_entry(u8* block, u32 offset, u32 inode, u8 type, u16 rec_len,
                         const char* name, u8 name_length) {
            store32(block + offset, inode);
            store16(block + offset + 4, rec_len);

            block[offset + 6] = name_length;
            block[offset + 7] = type;

            for (u8 i = 0; i < name_length; ++i) {
                block[offset + 8 + i] = static_cast<u8>(name[i]);
            }
        }

        bool verify_block(const volume& v, const inode_record& dir, const u8* block) {
            if (!v.metadata_csum())
                return true;

            const u32 usable = usable_bytes(v);

            if (load32(block + usable) != 0 || load16(block + usable + 4) != 12 ||
                block[usable + 6] != 0 || block[usable + 7] != dirent_checksum_type)
                return false;

            u8 number[4];
            u8 generation[4];

            store32(number, dir.number);
            store32(generation, dir.generation());

            u32 value = crc32c(v.checksum_seed(), number, sizeof number);

            value = crc32c(value, generation, sizeof generation);
            value = crc32c(value, block, v.block_size() - dirent_tail_size);

            return value == load32(block + usable + 8);
        }

        class walker {
            public:
            walker(const u8* block, u32 usable, bool filetype = true)
                : _block(block), _usable(usable), _filetype(filetype) {}

            bool next(dirent_view& view) {
                if (!_valid || _offset >= _usable)
                    return false;

                if (_usable - _offset < 8) {
                    _valid = false;

                    return false;
                }

                const u32 inode   = load32(_block + _offset);
                const u16 rec_len = load16(_block + _offset + 4);
                const u32 name_len =
                    _filetype ? _block[_offset + 6] : load16(_block + _offset + 6);
                const u8 type = _filetype ? _block[_offset + 7] : dirent_unknown;

                if (rec_len < 8 || (rec_len & 3) != 0 || rec_len > _usable - _offset ||
                    name_len > static_cast<u32>(rec_len) - 8 || name_len > 255) {
                    _valid = false;

                    return false;
                }

                view.inode    = inode;
                view.type     = type;
                view.name_len = static_cast<u8>(name_len);
                view.rec_len  = rec_len;
                view.offset   = _offset;
                view.name     = _block + _offset + 8;

                _offset += rec_len;

                return true;
            }

            bool valid() const {
                return _valid;
            }

            private:
            const u8* _block;
            u32       _usable;
            bool      _filetype;
            u32       _offset = 0;
            bool      _valid  = true;
        };

        enum class region_scan { complete, stopped, invalid };

        region_scan scan_region(const u8* data, u32 usable, bool filetype,
                                directory::visit_fn fn, void* context) {
            walker      scan(data, usable, filetype);
            dirent_view entry{};

            while (scan.next(entry)) {
                if (entry.inode == 0)
                    continue;

                if (!fn(context, entry))
                    return region_scan::stopped;
            }

            return scan.valid() ? region_scan::complete : region_scan::invalid;
        }

        struct lookup_state {
            const char* name;
            u8          length;
            u32         inode;
            u8          type;
            bool        found;
        };

        bool lookup_visit(void* context, const dirent_view& entry) {
            auto& state = *static_cast<lookup_state*>(context);

            if (!name_matches(entry.name, entry.name_len, state.name, state.length))
                return true;

            state.inode = entry.inode;
            state.type  = entry.type;
            state.found = true;

            return false;
        }

        struct empty_state {
            bool empty;
        };

        bool empty_visit(void* context, const dirent_view& entry) {
            auto& state = *static_cast<empty_state*>(context);

            if (name_is_self(entry) || name_is_parent(entry))
                return true;

            state.empty = false;

            return false;
        }

        struct dx_geometry {
            u32  block_size;
            u32  usable;
            u32  root_limit;
            u32  node_limit;
            u8   root_hash_version;
            u8   hash_version;
            u32  hash_flags;
            bool csum;
        };

        struct dx_frame {
            u32 logical;
            u32 count;
            u32 limit;
            u32 index;
            u32 child;
            u32 next;
            u32 lower;
            u32 upper;
        };

        struct dx_split {
            u32 key;
            u32 block;
        };

        struct dx_root_header {
            u8  depth;
            u32 count;
            u32 limit;
        };

        dx_geometry make_dx_geometry(const volume& v) {
            dx_geometry g{};

            g.block_size = v.block_size();
            g.usable     = usable_bytes(v);
            g.csum       = v.metadata_csum();
            g.hash_flags = v.sb().flags();

            const u32 tail = g.csum ? dx_tail_size : 0;

            g.root_limit =
                (g.block_size - 12 - 12 - dx_header_size - tail) / dx_entry_size;
            g.node_limit = (g.block_size - dx_header_size - tail) / dx_entry_size;

            return g;
        }

        u32 max_index_depth(const volume& v) {
            return (v.feature_incompat() & incompat_largedir) != 0 ? 3 : 2;
        }

        u32 dx_key(const u8* block, u32 count_offset, u32 index) {
            return load32(block + count_offset + index * dx_entry_size);
        }

        u32 dx_child(const u8* block, u32 count_offset, u32 index) {
            return load32(block + count_offset + index * dx_entry_size + 4) &
                   dx_block_mask;
        }

        u32 dx_search(const u8* block, u32 count_offset, u32 count, u32 hash) {
            u32 low   = 1;
            u32 high  = count > 1 ? count - 1 : 0;
            u32 found = 0;

            while (low <= high) {
                const u32 mid = low + (high - low) / 2;
                const u32 key = dx_key(block, count_offset, mid);

                if (key > hash) {
                    if (mid == 0)
                        break;

                    high = mid - 1;
                }
                else {
                    found = mid;
                    low   = mid + 1;
                }
            }

            return found;
        }

        bool dx_children_valid(const volume& v, const inode_record& dir, const u8* block,
                               u32 count_offset, u32 count) {
            if (v.block_size() == 0)
                return false;

            const u64 blocks = dir.size() / v.block_size();

            for (u32 i = 0; i < count; ++i) {
                const u32 child = dx_child(block, count_offset, i);

                if (child == 0 || child >= blocks)
                    return false;
            }

            return true;
        }

        bool dx_order_valid(const u8* block, u32 count_offset, u32 count) {
            u32 previous = 0;

            for (u32 i = 1; i < count; ++i) {
                const u32 key = dx_key(block, count_offset, i) & ~u32{1};
                if (key < previous)
                    return false;

                previous = key;
            }

            return true;
        }

        bool verify_dx_tail(const volume& v, const inode_record& dir, const u8* block,
                            u32 count_offset, u32 limit, u32 count) {
            if (!v.metadata_csum())
                return true;

            const u32 tail_offset = count_offset + limit * dx_entry_size;

            if (tail_offset + dx_tail_size != v.block_size())
                return false;

            u8 tail[dx_tail_size]{};

            for (u32 i = 0; i < dx_tail_size; ++i) {
                tail[i] = block[tail_offset + i];
            }

            const u32 expected = load32(tail + 4);

            for (u32 i = 4; i < dx_tail_size; ++i) {
                tail[i] = 0;
            }

            u8 number[4];
            u8 generation[4];

            store32(number, dir.number);
            store32(generation, dir.generation());

            u32 value = crc32c(v.checksum_seed(), number, sizeof number);

            value = crc32c(value, generation, sizeof generation);
            value = crc32c(value, block, count_offset + count * dx_entry_size);
            value = crc32c(value, tail, sizeof tail);

            return value == expected;
        }

        void finish_dx_tail(const volume& v, const inode_record& dir, u8* block,
                            u32 count_offset, u32 limit, u32 count) {
            if (!v.metadata_csum())
                return;

            const u32 tail_offset = count_offset + limit * dx_entry_size;
            u8        tail[dx_tail_size]{};

            for (u32 i = 0; i < dx_tail_size; ++i) {
                block[tail_offset + i] = 0;
            }

            u8 number[4];
            u8 generation[4];

            store32(number, dir.number);
            store32(generation, dir.generation());

            u32 value = crc32c(v.checksum_seed(), number, sizeof number);

            value = crc32c(value, generation, sizeof generation);
            value = crc32c(value, block, count_offset + count * dx_entry_size);
            value = crc32c(value, tail, sizeof tail);

            store32(block + tail_offset + 4, value);
        }

        void zero_dx_unused(u8* block, u32 count_offset, u32 count, u32 limit) {
            const u32 begin = count_offset + count * dx_entry_size;
            const u32 end   = count_offset + limit * dx_entry_size;

            for (u32 i = begin; i < end; ++i) {
                block[i] = 0;
            }
        }

        void dx_insert_entry(u8* block, u32 count_offset, u32 count, u32 position,
                             u32 key, u32 child) {
            u8* base = block + count_offset;

            for (u32 i = count; i > position; --i) {
                store32(base + i * dx_entry_size, load32(base + (i - 1) * dx_entry_size));
                store32(base + i * dx_entry_size + 4,
                        load32(base + (i - 1) * dx_entry_size + 4));
            }

            store32(base + position * dx_entry_size, key);
            store32(base + position * dx_entry_size + 4, child);
        }

        bool read_index_block(volume& v, const inode_record& dir, u32 logical,
                              u8* block) {
            u64 physical = 0;

            if (!extent::map(v, dir, logical, physical) || physical == 0)
                return false;

            return v.read_block(physical, block);
        }

        bool write_index_block(volume& v, const inode_record& dir, u32 logical,
                               const u8* block) {
            u64 physical = 0;

            if (!extent::map(v, dir, logical, physical) || physical == 0)
                return false;

            return v.write_block(physical, block);
        }

        core::task<bool> write_index_block_async(volume& v, const inode_record& dir,
                                                 u32 logical, const u8* block,
                                                 core::cltoken token) {
            u64 physical = 0;

            if (!task_ok(co_await extent::map_async(v, dir, logical, physical, token)) ||
                physical == 0)
                co_return false;

            co_return task_ok(co_await v.write_block_async(physical, block, token));
        }

        bool read_dx_root(volume& v, const inode_record& dir, dx_geometry& g, u8* block,
                          dx_root_header& header) {
            if (g.block_size < 0x40 || !read_index_block(v, dir, 0, block))
                return false;

            if (load32(block) != dir.number || load16(block + 4) != 12 || block[6] != 1 ||
                block[8] != '.' || load32(block + 0x0C) == 0 ||
                load16(block + 0x10) != g.block_size - 12 || block[0x12] != 2 ||
                block[0x14] != '.' || block[0x15] != '.')
                return false;

            if (load32(block + dx_root_info_offset) != 0 ||
                block[dx_root_info_offset + 5] != dx_header_size ||
                block[dx_root_info_offset + 7] != 0)
                return false;

            g.root_hash_version = block[dx_root_info_offset + 4];
            g.hash_version = effective_hash_version(g.root_hash_version, g.hash_flags);

            if (g.root_hash_version > 6)
                return false;

            header.depth = block[dx_root_info_offset + 6];

            if (header.depth > max_index_depth(v))
                return false;

            header.limit = load16(block + dx_root_count_offset);
            header.count = load16(block + dx_root_count_offset + 2);

            if (header.count < 1 || header.count > header.limit ||
                header.limit != g.root_limit)
                return false;

            if (!verify_dx_tail(v, dir, block, dx_root_count_offset, header.limit,
                                header.count) ||
                !dx_order_valid(block, dx_root_count_offset, header.count) ||
                !dx_children_valid(v, dir, block, dx_root_count_offset, header.count))
                return false;

            return true;
        }

        bool read_dx_node(volume& v, const inode_record& dir, const dx_geometry& g,
                          const u8* block, u32& count, u32& limit) {
            if (!is_index_block(block, g.block_size))
                return false;

            limit = load16(block + dx_node_count_offset);
            count = load16(block + dx_node_count_offset + 2);

            if (count < 1 || count > limit || limit != g.node_limit)
                return false;

            if (!verify_dx_tail(v, dir, block, dx_node_count_offset, limit, count) ||
                !dx_order_valid(block, dx_node_count_offset, count) ||
                !dx_children_valid(v, dir, block, dx_node_count_offset, count))
                return false;

            return true;
        }

        void fill_frame(const u8* block, u32 count_offset, u32 count, u32 limit, u32 hash,
                        u32 logical, dx_frame& frame) {
            frame.logical = logical;
            frame.count   = count;
            frame.limit   = limit;
            frame.index   = dx_search(block, count_offset, count, hash);
            frame.child   = dx_child(block, count_offset, frame.index);
            frame.next    = frame.index + 1 < count
                                ? dx_child(block, count_offset, frame.index + 1)
                                : 0;
            frame.lower =
                frame.index == 0 ? 0 : dx_key(block, count_offset, frame.index) & ~u32{1};
            frame.upper = frame.index + 1 < count
                              ? dx_key(block, count_offset, frame.index + 1) & ~u32{1}
                              : 0xFFFFFFFEu;
        }

        long dx_probe(volume& v, const inode_record& dir, dx_geometry& g,
                      const char* name, u8 length, dx_frame* frames, u8& depth, u32& leaf,
                      u32& hash) {
            if (dir.size() == 0 || dir.size() % g.block_size != 0)
                return -EINVAL;

            u8 block[4096];

            dx_root_header header{};

            if (!read_dx_root(v, dir, g, block, header))
                return -EIO;

            if (!directory_hash_supported(g.hash_version))
                return -EOPNOTSUPP;

            hash = directory_hash(v, name, length, g.root_hash_version, g.hash_flags);

            fill_frame(block, dx_root_count_offset, header.count, header.limit, hash, 0,
                       frames[0]);

            u32 child = frames[0].child;

            for (u8 level = 1; level <= header.depth; ++level) {
                for (u8 previous = 0; previous < level; ++previous) {
                    if (frames[previous].logical == child)
                        return -EIO;
                }

                if (!read_index_block(v, dir, child, block))
                    return -EIO;

                u32 count = 0;
                u32 limit = 0;

                if (!read_dx_node(v, dir, g, block, count, limit))
                    return -EIO;

                fill_frame(block, dx_node_count_offset, count, limit, hash, child,
                           frames[level]);

                child = frames[level].child;
            }

            depth = header.depth;
            leaf  = child;

            if (leaf == 0 || leaf >= dir.size() / g.block_size)
                return -EIO;

            return 0;
        }

        bool scan_leaf(volume& v, const inode_record& dir, const dx_geometry& g,
                       u32 logical, lookup_state& state) {
            u64 physical = 0;

            if (!extent::map(v, dir, logical, physical) || physical == 0)
                return false;

            u8 block[4096];

            if (!v.read_block(physical, block) || !verify_block(v, dir, block))
                return false;

            walker      scan(block, g.usable);
            dirent_view entry{};

            while (scan.next(entry)) {
                if (entry.inode == 0)
                    continue;

                if (!name_matches(entry.name, entry.name_len, state.name, state.length))
                    continue;

                state.inode = entry.inode;
                state.type  = entry.type;
                state.found = true;

                return true;
            }

            return scan.valid();
        }

        bool find_indexed(volume& v, const inode_record& dir, const char* name, u8 length,
                          u32& inode, u8& type) {
            dx_geometry g = make_dx_geometry(v);
            dx_frame    frames[dx_max_frames]{};

            u8  depth = 0;
            u32 leaf  = 0;
            u32 hash  = 0;

            if (dx_probe(v, dir, g, name, length, frames, depth, leaf, hash) < 0)
                return false;

            lookup_state state{name, length, 0, 0, false};

            if (!scan_leaf(v, dir, g, leaf, state))
                return false;

            const dx_frame& frame = frames[depth];

            if (!state.found && hash == frame.upper && frame.next != 0 &&
                frame.next != leaf && !scan_leaf(v, dir, g, frame.next, state))
                return false;

            if (!state.found)
                return false;

            inode = state.inode;
            type  = state.type;

#if defined(ASTIA_EXT4_TEST_HOOKS)
            ++indexed_lookup_hits;
#endif

            return true;
        }

        core::task<bool> read_index_block_async(volume& v, const inode_record& dir,
                                                u32 logical, u8* block,
                                                core::cltoken token) {
            u64 physical = 0;

            if (!task_ok(co_await extent::map_async(v, dir, logical, physical, token)) ||
                physical == 0)
                co_return false;

            auto read = co_await v.read_block_async(physical, block, token);

            co_return task_ok(read);
        }

        core::task<bool> read_dx_root_async(volume& v, const inode_record& dir,
                                            dx_geometry& g, u8* block,
                                            dx_root_header& header, core::cltoken token) {
            if (g.block_size < 0x40 ||
                !task_ok(co_await read_index_block_async(v, dir, 0, block, token)))
                co_return false;

            if (load32(block) != dir.number || load16(block + 4) != 12 || block[6] != 1 ||
                block[8] != '.' || load32(block + 0x0C) == 0 ||
                load16(block + 0x10) != g.block_size - 12 || block[0x12] != 2 ||
                block[0x14] != '.' || block[0x15] != '.')
                co_return false;

            if (load32(block + dx_root_info_offset) != 0 ||
                block[dx_root_info_offset + 5] != dx_header_size ||
                block[dx_root_info_offset + 7] != 0)
                co_return false;

            g.root_hash_version = block[dx_root_info_offset + 4];
            g.hash_version = effective_hash_version(g.root_hash_version, g.hash_flags);

            if (g.root_hash_version > 6)
                co_return false;

            header.depth = block[dx_root_info_offset + 6];

            if (header.depth > max_index_depth(v))
                co_return false;

            header.limit = load16(block + dx_root_count_offset);
            header.count = load16(block + dx_root_count_offset + 2);

            if (header.count < 1 || header.count > header.limit ||
                header.limit != g.root_limit)
                co_return false;

            if (!verify_dx_tail(v, dir, block, dx_root_count_offset, header.limit,
                                header.count) ||
                !dx_order_valid(block, dx_root_count_offset, header.count) ||
                !dx_children_valid(v, dir, block, dx_root_count_offset, header.count))
                co_return false;

            co_return true;
        }

        core::task<long> dx_probe_async(volume& v, const inode_record& dir,
                                        dx_geometry& g, const char* name, u8 length,
                                        dx_frame* frames, u8& depth, u32& leaf, u32& hash,
                                        core::cltoken token) {
            if (dir.size() == 0 || dir.size() % g.block_size != 0)
                co_return -EINVAL;

            u8 block[4096];

            dx_root_header header{};

            if (!task_ok(co_await read_dx_root_async(v, dir, g, block, header, token)))
                co_return -EIO;

            if (!directory_hash_supported(g.hash_version))
                co_return -EOPNOTSUPP;

            hash = directory_hash(v, name, length, g.root_hash_version, g.hash_flags);

            fill_frame(block, dx_root_count_offset, header.count, header.limit, hash, 0,
                       frames[0]);

            u32 child = frames[0].child;

            for (u8 level = 1; level <= header.depth; ++level) {
                for (u8 previous = 0; previous < level; ++previous) {
                    if (frames[previous].logical == child)
                        co_return -EIO;
                }

                if (!task_ok(
                        co_await read_index_block_async(v, dir, child, block, token)))
                    co_return -EIO;

                u32 count = 0;
                u32 limit = 0;

                if (!read_dx_node(v, dir, g, block, count, limit))
                    co_return -EIO;

                fill_frame(block, dx_node_count_offset, count, limit, hash, child,
                           frames[level]);

                child = frames[level].child;
            }

            depth = header.depth;
            leaf  = child;

            if (leaf == 0 || leaf >= dir.size() / g.block_size)
                co_return -EIO;

            co_return 0;
        }

        core::task<bool> scan_leaf_async(volume& v, const inode_record& dir,
                                         const dx_geometry& g, u32 logical,
                                         lookup_state& state, core::cltoken token) {
            u64 physical = 0;

            if (!task_ok(co_await extent::map_async(v, dir, logical, physical, token)) ||
                physical == 0)
                co_return false;

            u8 block[4096];

            if (!task_ok(co_await v.read_block_async(physical, block, token)) ||
                !verify_block(v, dir, block))
                co_return false;

            walker      scan(block, g.usable);
            dirent_view entry{};

            while (scan.next(entry)) {
                if (entry.inode == 0)
                    continue;

                if (!name_matches(entry.name, entry.name_len, state.name, state.length))
                    continue;

                state.inode = entry.inode;
                state.type  = entry.type;
                state.found = true;

                co_return true;
            }

            co_return scan.valid();
        }

        core::task<bool> find_indexed_async(volume& v, const inode_record& dir,
                                            const char* name, u8 length, u32& inode,
                                            u8& type, core::cltoken token) {
            dx_geometry g = make_dx_geometry(v);
            dx_frame    frames[dx_max_frames]{};

            u8  depth = 0;
            u32 leaf  = 0;
            u32 hash  = 0;

            if (task_code(co_await dx_probe_async(v, dir, g, name, length, frames, depth,
                                                  leaf, hash, token)) < 0)
                co_return false;

            lookup_state state{name, length, 0, 0, false};

            if (!task_ok(co_await scan_leaf_async(v, dir, g, leaf, state, token)))
                co_return false;

            const dx_frame& frame = frames[depth];

            if (!state.found && hash == frame.upper && frame.next != 0 &&
                frame.next != leaf &&
                !task_ok(co_await scan_leaf_async(v, dir, g, frame.next, state, token)))
                co_return false;

            if (!state.found)
                co_return false;

            inode = state.inode;
            type  = state.type;

#if defined(ASTIA_EXT4_TEST_HOOKS)
            ++indexed_lookup_hits;
#endif

            co_return true;
        }

        long try_insert_dx_leaf(volume& v, const inode_record& dir, const dx_geometry& g,
                                u32 logical, u32 lower, u32 upper, const char* name,
                                u8 length, u32 inode, u8 type) {
            u64 physical = 0;

            if (!extent::map(v, dir, logical, physical) || physical == 0)
                return -EIO;

            u8 block[4096];

            if (!v.read_block(physical, block) || !verify_block(v, dir, block))
                return -EIO;

            const u32 usable = g.usable;
            const u32 needed = dx_header_size + round_up4(length);

            walker      scan(block, usable);
            dirent_view entry{};

            u32  split_offset = 0;
            u16  split_rec    = 0;
            u32  split_min    = 0;
            bool split        = false;
            bool split_free   = false;

            while (scan.next(entry)) {
                if (entry.inode != 0) {
                    const u32 hash =
                        directory_hash(v, reinterpret_cast<const char*>(entry.name),
                                       entry.name_len, g.root_hash_version, g.hash_flags);

                    if (hash < lower || hash > upper)
                        return -EIO;

                    if (name_matches(entry.name, entry.name_len, name, length))
                        return -EEXIST;
                }

                const u32 minimum = entry.inode == 0
                                        ? dx_header_size
                                        : dx_header_size + round_up4(entry.name_len);

                if (!split && entry.rec_len >= needed + minimum) {
                    split_offset = entry.offset;
                    split_rec    = entry.rec_len;
                    split_min    = minimum;
                    split        = true;
                    split_free   = entry.inode == 0;
                }
            }

            if (!scan.valid())
                return -EIO;

            if (!split)
                return 1;

            if (split_free) {
                store_entry(block, split_offset, inode, type, static_cast<u16>(needed),
                            name, length);
                store_entry(block, split_offset + needed, 0, 0,
                            static_cast<u16>(split_rec - needed), nullptr, 0);
            }
            else {
                store16(block + split_offset + 4, static_cast<u16>(split_min));
                store_entry(block, split_offset + split_min, inode, type,
                            static_cast<u16>(split_rec - split_min), name, length);
            }

            directory::finish_block(v, dir, block);

            if (!v.write_block(physical, block))
                return -EIO;

            return 0;
        }

        core::task<long> try_insert_dx_leaf_async(volume& v, const inode_record& dir,
                                                  const dx_geometry& g, u32 logical,
                                                  u32 lower, u32 upper, const char* name,
                                                  u8 length, u32 inode, u8 type,
                                                  core::cltoken token) {
            u64 physical = 0;

            if (!task_ok(co_await extent::map_async(v, dir, logical, physical, token)) ||
                physical == 0)
                co_return -EIO;

            u8 block[4096];

            if (!task_ok(co_await v.read_block_async(physical, block, token)) ||
                !verify_block(v, dir, block))
                co_return -EIO;

            const u32 usable = g.usable;
            const u32 needed = dx_header_size + round_up4(length);

            walker      scan(block, usable);
            dirent_view entry{};

            u32  split_offset = 0;
            u16  split_rec    = 0;
            u32  split_min    = 0;
            bool split        = false;
            bool split_free   = false;

            while (scan.next(entry)) {
                if (entry.inode != 0) {
                    const u32 hash =
                        directory_hash(v, reinterpret_cast<const char*>(entry.name),
                                       entry.name_len, g.root_hash_version, g.hash_flags);

                    if (hash < lower || hash > upper)
                        co_return -EIO;

                    if (name_matches(entry.name, entry.name_len, name, length))
                        co_return -EEXIST;
                }

                const u32 minimum = entry.inode == 0
                                        ? dx_header_size
                                        : dx_header_size + round_up4(entry.name_len);

                if (!split && entry.rec_len >= needed + minimum) {
                    split_offset = entry.offset;
                    split_rec    = entry.rec_len;
                    split_min    = minimum;
                    split        = true;
                    split_free   = entry.inode == 0;
                }
            }

            if (!scan.valid())
                co_return -EIO;

            if (!split)
                co_return 1;

            if (split_free) {
                store_entry(block, split_offset, inode, type, static_cast<u16>(needed),
                            name, length);
                store_entry(block, split_offset + needed, 0, 0,
                            static_cast<u16>(split_rec - needed), nullptr, 0);
            }
            else {
                store16(block + split_offset + 4, static_cast<u16>(split_min));
                store_entry(block, split_offset + split_min, inode, type,
                            static_cast<u16>(split_rec - split_min), name, length);
            }

            directory::finish_block(v, dir, block);

            if (!task_ok(co_await v.write_block_async(physical, block, token)))
                co_return -EIO;

            co_return 0;
        }

        bool append_dx_block(volume& v, space& alloc, inode_record& dir, u32& logical,
                             u64& physical) {
            const u32 block_size = v.block_size();

            if (block_size == 0 || dir.size() % block_size != 0)
                return false;

            const u64 count = dir.size() / block_size;
            if (count > dx_block_mask)
                return false;

            if (!extent::map_or_alloc(v, alloc, dir, static_cast<u32>(count), physical))
                return false;

            dir.set_size(dir.size() + block_size);

            logical = static_cast<u32>(count);

            return true;
        }

        core::task<bool> append_dx_block_async(volume& v, space& alloc, inode_record& dir,
                                               u32& logical, u64& physical,
                                               core::cltoken token) {
            const u32 block_size = v.block_size();

            if (block_size == 0 || dir.size() % block_size != 0)
                co_return false;

            const u64 count = dir.size() / block_size;
            if (count > dx_block_mask)
                co_return false;

            if (!task_ok(co_await extent::map_or_alloc_async(
                    v, alloc, dir, static_cast<u32>(count), physical, token)))
                co_return false;

            dir.set_size(dir.size() + block_size);

            logical = static_cast<u32>(count);

            co_return true;
        }

        long split_dx_leaf(volume& v, space& alloc, inode_record& dir,
                           const dx_geometry& g, u32 logical, u32 hash, const char* name,
                           u8 length, u32 inode, u8 type, dx_split& split_out) {
            u64 physical = 0;

            if (!extent::map(v, dir, logical, physical) || physical == 0)
                return -EIO;

            u8 leaf[4096];

            if (!v.read_block(physical, leaf) || !verify_block(v, dir, leaf))
                return -EIO;

            u32 hashes[dx_max_map_entries];
            u16 offsets[dx_max_map_entries];
            u32 count = 0;

            walker      scan(leaf, g.usable);
            dirent_view entry{};

            while (scan.next(entry)) {
                if (entry.inode == 0 || entry.name_len == 0)
                    continue;

                if (count >= dx_max_map_entries)
                    return -EIO;

                hashes[count] =
                    directory_hash(v, reinterpret_cast<const char*>(entry.name),
                                   entry.name_len, g.root_hash_version, g.hash_flags);
                offsets[count] = static_cast<u16>(entry.offset);

                ++count;
            }

            if (!scan.valid() || count < 2)
                return count < 2 ? -ENOSPC : -EIO;

            for (u32 i = 1; i < count; ++i) {
                const u32 hash_value = hashes[i];
                const u16 offset     = offsets[i];
                u32       j          = i;

                while (j > 0 && hashes[j - 1] > hash_value) {
                    hashes[j]  = hashes[j - 1];
                    offsets[j] = offsets[j - 1];

                    --j;
                }

                hashes[j]  = hash_value;
                offsets[j] = offset;
            }

            u32 total = 0;
            u32 move  = 0;
            u32 index = count;

            while (index > 0) {
                --index;

                const u32 size = load16(leaf + offsets[index] + 4);

                if (total + size / 2 > g.block_size / 2)
                    break;

                total += size;

                ++move;
            }

            u32 split = index > 0 ? count - move : count / 2;

            if (split == 0 || split >= count)
                return -ENOSPC;

            const u32  hash2     = hashes[split];
            const bool continued = hashes[split - 1] == hash2;
            const bool to_new    = hash >= hash2;
            const u32  needed    = dx_header_size + round_up4(length);

            u32 size_first  = 0;
            u32 size_second = 0;

            for (u32 i = 0; i < count; ++i) {
                const u32 size = dx_header_size + round_up4(leaf[offsets[i] + 6]);

                if (i < split)
                    size_first += size;
                else
                    size_second += size;
            }

            if (to_new)
                size_second += needed;
            else
                size_first += needed;

            if (size_first > g.usable || size_second > g.usable)
                return -ENOSPC;

            u32 new_logical  = 0;
            u64 new_physical = 0;

            if (!append_dx_block(v, alloc, dir, new_logical, new_physical))
                return -ENOSPC;

            u8 work[4096];

            clear_bytes(work, g.block_size);

            u32 write_offset = 0;
            u32 last_offset  = 0;

            for (u32 i = split; i < count; ++i) {
                const u32 source   = offsets[i];
                const u8  name_len = leaf[source + 6];
                const u16 rec_len =
                    static_cast<u16>(dx_header_size + round_up4(name_len));

                store_entry(work, write_offset, load32(leaf + source), leaf[source + 7],
                            rec_len, reinterpret_cast<const char*>(leaf + source + 8),
                            name_len);

                last_offset = write_offset;
                write_offset += rec_len;
            }

            if (to_new) {
                store_entry(work, write_offset, inode, type, static_cast<u16>(needed),
                            name, length);

                last_offset = write_offset;
                write_offset += needed;
            }

            store16(work + last_offset + 4, static_cast<u16>(g.usable - last_offset));

            directory::finish_block(v, dir, work);

            if (!v.write_block(new_physical, work))
                return -EIO;

            clear_bytes(work, g.block_size);

            write_offset = 0;
            last_offset  = 0;

            for (u32 i = 0; i < split; ++i) {
                const u32 source   = offsets[i];
                const u8  name_len = leaf[source + 6];
                const u16 rec_len =
                    static_cast<u16>(dx_header_size + round_up4(name_len));

                store_entry(work, write_offset, load32(leaf + source), leaf[source + 7],
                            rec_len, reinterpret_cast<const char*>(leaf + source + 8),
                            name_len);

                last_offset = write_offset;
                write_offset += rec_len;
            }

            if (!to_new) {
                store_entry(work, write_offset, inode, type, static_cast<u16>(needed),
                            name, length);

                last_offset = write_offset;
                write_offset += needed;
            }

            store16(work + last_offset + 4, static_cast<u16>(g.usable - last_offset));

            directory::finish_block(v, dir, work);

            if (!v.write_block(physical, work))
                return -EIO;

            split_out.key   = hash2 + (continued ? 1 : 0);
            split_out.block = new_logical;

            return 0;
        }

        core::task<long> split_dx_leaf_async(volume& v, space& alloc, inode_record& dir,
                                             const dx_geometry& g, u32 logical, u32 hash,
                                             const char* name, u8 length, u32 inode,
                                             u8 type, dx_split& split_out,
                                             core::cltoken token) {
            u64 physical = 0;

            if (!task_ok(co_await extent::map_async(v, dir, logical, physical, token)) ||
                physical == 0)
                co_return -EIO;

            u8 leaf[4096];

            if (!task_ok(co_await v.read_block_async(physical, leaf, token)) ||
                !verify_block(v, dir, leaf))
                co_return -EIO;

            u32 hashes[dx_max_map_entries];
            u16 offsets[dx_max_map_entries];
            u32 count = 0;

            walker      scan(leaf, g.usable);
            dirent_view entry{};

            while (scan.next(entry)) {
                if (entry.inode == 0 || entry.name_len == 0)
                    continue;

                if (count >= dx_max_map_entries)
                    co_return -EIO;

                hashes[count] =
                    directory_hash(v, reinterpret_cast<const char*>(entry.name),
                                   entry.name_len, g.root_hash_version, g.hash_flags);
                offsets[count] = static_cast<u16>(entry.offset);

                ++count;
            }

            if (!scan.valid() || count < 2)
                co_return count < 2 ? -ENOSPC : -EIO;

            for (u32 i = 1; i < count; ++i) {
                const u32 hash_value = hashes[i];
                const u16 offset     = offsets[i];
                u32       j          = i;

                while (j > 0 && hashes[j - 1] > hash_value) {
                    hashes[j]  = hashes[j - 1];
                    offsets[j] = offsets[j - 1];

                    --j;
                }

                hashes[j]  = hash_value;
                offsets[j] = offset;
            }

            u32 total = 0;
            u32 move  = 0;
            u32 index = count;

            while (index > 0) {
                --index;

                const u32 size = load16(leaf + offsets[index] + 4);

                if (total + size / 2 > g.block_size / 2)
                    break;

                total += size;

                ++move;
            }

            u32 split = index > 0 ? count - move : count / 2;

            if (split == 0 || split >= count)
                co_return -ENOSPC;

            const u32  hash2     = hashes[split];
            const bool continued = hashes[split - 1] == hash2;
            const bool to_new    = hash >= hash2;
            const u32  needed    = dx_header_size + round_up4(length);

            u32 size_first  = 0;
            u32 size_second = 0;

            for (u32 i = 0; i < count; ++i) {
                const u32 size = dx_header_size + round_up4(leaf[offsets[i] + 6]);

                if (i < split)
                    size_first += size;
                else
                    size_second += size;
            }

            if (to_new)
                size_second += needed;
            else
                size_first += needed;

            if (size_first > g.usable || size_second > g.usable)
                co_return -ENOSPC;

            u32 new_logical  = 0;
            u64 new_physical = 0;

            if (!task_ok(co_await append_dx_block_async(v, alloc, dir, new_logical,
                                                        new_physical, token)))
                co_return -ENOSPC;

            u8 work[4096];

            clear_bytes(work, g.block_size);

            u32 write_offset = 0;
            u32 last_offset  = 0;

            for (u32 i = split; i < count; ++i) {
                const u32 source   = offsets[i];
                const u8  name_len = leaf[source + 6];
                const u16 rec_len =
                    static_cast<u16>(dx_header_size + round_up4(name_len));

                store_entry(work, write_offset, load32(leaf + source), leaf[source + 7],
                            rec_len, reinterpret_cast<const char*>(leaf + source + 8),
                            name_len);

                last_offset = write_offset;
                write_offset += rec_len;
            }

            if (to_new) {
                store_entry(work, write_offset, inode, type, static_cast<u16>(needed),
                            name, length);

                last_offset = write_offset;
                write_offset += needed;
            }

            store16(work + last_offset + 4, static_cast<u16>(g.usable - last_offset));

            directory::finish_block(v, dir, work);

            if (!task_ok(co_await v.write_block_async(new_physical, work, token)))
                co_return -EIO;

            clear_bytes(work, g.block_size);

            write_offset = 0;
            last_offset  = 0;

            for (u32 i = 0; i < split; ++i) {
                const u32 source   = offsets[i];
                const u8  name_len = leaf[source + 6];
                const u16 rec_len =
                    static_cast<u16>(dx_header_size + round_up4(name_len));

                store_entry(work, write_offset, load32(leaf + source), leaf[source + 7],
                            rec_len, reinterpret_cast<const char*>(leaf + source + 8),
                            name_len);

                last_offset = write_offset;
                write_offset += rec_len;
            }

            if (!to_new) {
                store_entry(work, write_offset, inode, type, static_cast<u16>(needed),
                            name, length);

                last_offset = write_offset;
                write_offset += needed;
            }

            store16(work + last_offset + 4, static_cast<u16>(g.usable - last_offset));

            directory::finish_block(v, dir, work);

            if (!task_ok(co_await v.write_block_async(physical, work, token)))
                co_return -EIO;

            split_out.key   = hash2 + (continued ? 1 : 0);
            split_out.block = new_logical;

            co_return 0;
        }

        long insert_index_entry(volume& v, inode_record& dir, const dx_frame& frame,
                                bool root, u32 position, const dx_split& split) {
            u8 block[4096];

            if (!read_index_block(v, dir, frame.logical, block))
                return -EIO;

            const u32 count_offset = root ? dx_root_count_offset : dx_node_count_offset;
            const u32 limit        = load16(block + count_offset);
            const u32 count        = load16(block + count_offset + 2);

            if (count != frame.count || limit != frame.limit || count >= limit ||
                position > count)
                return -EIO;

            dx_insert_entry(block, count_offset, count, position, split.key, split.block);
            store16(block + count_offset + 2, static_cast<u16>(count + 1));
            zero_dx_unused(block, count_offset, count + 1, limit);
            finish_dx_tail(v, dir, block, count_offset, limit, count + 1);

            if (!write_index_block(v, dir, frame.logical, block))
                return -EIO;

            return 0;
        }

        core::task<long> insert_index_entry_async(volume& v, inode_record& dir,
                                                  const dx_frame& frame, bool root,
                                                  u32 position, const dx_split& split,
                                                  core::cltoken token) {
            u8 block[4096];

            if (!task_ok(
                    co_await read_index_block_async(v, dir, frame.logical, block, token)))
                co_return -EIO;

            const u32 count_offset = root ? dx_root_count_offset : dx_node_count_offset;
            const u32 limit        = load16(block + count_offset);
            const u32 count        = load16(block + count_offset + 2);

            if (count != frame.count || limit != frame.limit || count >= limit ||
                position > count)
                co_return -EIO;

            dx_insert_entry(block, count_offset, count, position, split.key, split.block);
            store16(block + count_offset + 2, static_cast<u16>(count + 1));
            zero_dx_unused(block, count_offset, count + 1, limit);
            finish_dx_tail(v, dir, block, count_offset, limit, count + 1);

            if (!task_ok(co_await write_index_block_async(v, dir, frame.logical, block,
                                                          token)))
                co_return -EIO;

            co_return 0;
        }

        long grow_root(volume& v, space& alloc, inode_record& dir, const dx_geometry& g,
                       const dx_frame& frame, u8 depth, u32 position,
                       const dx_split& split) {
            u8 root[4096];

            if (!read_index_block(v, dir, 0, root))
                return -EIO;

            const u32 count = load16(root + dx_root_count_offset + 2);
            const u32 limit = load16(root + dx_root_count_offset);

            if (count != frame.count || limit != frame.limit || count > limit ||
                position > count)
                return -EIO;

            u32 new_logical  = 0;
            u64 new_physical = 0;

            if (!append_dx_block(v, alloc, dir, new_logical, new_physical))
                return -ENOSPC;

            u8 node[4096];

            clear_bytes(node, g.block_size);

            store32(node, 0);
            store16(node + 4, static_cast<u16>(g.block_size));

            node[6] = 0;
            node[7] = 0;

            store16(node + dx_node_count_offset, static_cast<u16>(g.node_limit));

            for (u32 i = 0; i < count; ++i) {
                store32(node + dx_node_count_offset + i * dx_entry_size,
                        load32(root + dx_root_count_offset + i * dx_entry_size));
                store32(node + dx_node_count_offset + i * dx_entry_size + 4,
                        load32(root + dx_root_count_offset + i * dx_entry_size + 4));
            }

            dx_insert_entry(node, dx_node_count_offset, count, position, split.key,
                            split.block);
            store16(node + dx_node_count_offset + 2, static_cast<u16>(count + 1));
            zero_dx_unused(node, dx_node_count_offset, count + 1, g.node_limit);
            finish_dx_tail(v, dir, node, dx_node_count_offset, g.node_limit, count + 1);

            if (!v.write_block(new_physical, node))
                return -EIO;

            store16(root + dx_root_count_offset + 2, 1);
            store32(root + dx_root_count_offset + 4, new_logical);

            root[dx_root_info_offset + 6] = static_cast<u8>(depth + 1);

            zero_dx_unused(root, dx_root_count_offset, 1, g.root_limit);
            finish_dx_tail(v, dir, root, dx_root_count_offset, g.root_limit, 1);

            if (!write_index_block(v, dir, 0, root))
                return -EIO;

            return 0;
        }

        core::task<long> grow_root_async(volume& v, space& alloc, inode_record& dir,
                                         const dx_geometry& g, const dx_frame& frame,
                                         u8 depth, u32 position, const dx_split& split,
                                         core::cltoken token) {
            u8 root[4096];

            if (!task_ok(co_await read_index_block_async(v, dir, 0, root, token)))
                co_return -EIO;

            const u32 count = load16(root + dx_root_count_offset + 2);
            const u32 limit = load16(root + dx_root_count_offset);

            if (count != frame.count || limit != frame.limit || count > limit ||
                position > count)
                co_return -EIO;

            u32 new_logical  = 0;
            u64 new_physical = 0;

            if (!task_ok(co_await append_dx_block_async(v, alloc, dir, new_logical,
                                                        new_physical, token)))
                co_return -ENOSPC;

            u8 node[4096];

            clear_bytes(node, g.block_size);

            store32(node, 0);
            store16(node + 4, static_cast<u16>(g.block_size));

            node[6] = 0;
            node[7] = 0;

            store16(node + dx_node_count_offset, static_cast<u16>(g.node_limit));

            for (u32 i = 0; i < count; ++i) {
                store32(node + dx_node_count_offset + i * dx_entry_size,
                        load32(root + dx_root_count_offset + i * dx_entry_size));
                store32(node + dx_node_count_offset + i * dx_entry_size + 4,
                        load32(root + dx_root_count_offset + i * dx_entry_size + 4));
            }

            dx_insert_entry(node, dx_node_count_offset, count, position, split.key,
                            split.block);
            store16(node + dx_node_count_offset + 2, static_cast<u16>(count + 1));
            zero_dx_unused(node, dx_node_count_offset, count + 1, g.node_limit);
            finish_dx_tail(v, dir, node, dx_node_count_offset, g.node_limit, count + 1);

            if (!task_ok(co_await v.write_block_async(new_physical, node, token)))
                co_return -EIO;

            store16(root + dx_root_count_offset + 2, 1);
            store32(root + dx_root_count_offset + 4, new_logical);

            root[dx_root_info_offset + 6] = static_cast<u8>(depth + 1);

            zero_dx_unused(root, dx_root_count_offset, 1, g.root_limit);
            finish_dx_tail(v, dir, root, dx_root_count_offset, g.root_limit, 1);

            if (!task_ok(co_await write_index_block_async(v, dir, 0, root, token)))
                co_return -EIO;

            co_return 0;
        }

        long split_dx_node(volume& v, space& alloc, inode_record& dir,
                           const dx_geometry& g, const dx_frame& frame,
                           const dx_split& split, dx_split& up) {
            u8 node[4096];

            if (!read_index_block(v, dir, frame.logical, node))
                return -EIO;

            const u32 count = load16(node + dx_node_count_offset + 2);
            const u32 limit = load16(node + dx_node_count_offset);

            if (count != frame.count || limit != frame.limit || count < 2)
                return count < 2 ? -ENOSPC : -EIO;

            const u32 split_index = count / 2;
            const u32 other_count = count - split_index;
            const u32 separator =
                dx_key(node, dx_node_count_offset, split_index) & ~u32{1};
            const u32 first_child = dx_child(node, dx_node_count_offset, split_index);

            u32 new_logical  = 0;
            u64 new_physical = 0;

            if (!append_dx_block(v, alloc, dir, new_logical, new_physical))
                return -ENOSPC;

            u8 fresh[4096];

            clear_bytes(fresh, g.block_size);

            store32(fresh, 0);
            store16(fresh + 4, static_cast<u16>(g.block_size));

            fresh[6] = 0;
            fresh[7] = 0;

            store16(fresh + dx_node_count_offset, static_cast<u16>(g.node_limit));
            store16(fresh + dx_node_count_offset + 2, static_cast<u16>(other_count));
            store32(fresh + dx_node_count_offset + 4, first_child);

            for (u32 i = 1; i < other_count; ++i) {
                const u32 source =
                    dx_node_count_offset + (split_index + i) * dx_entry_size;

                store32(fresh + dx_node_count_offset + i * dx_entry_size,
                        load32(node + source));
                store32(fresh + dx_node_count_offset + i * dx_entry_size + 4,
                        load32(node + source + 4));
            }

            store16(node + dx_node_count_offset + 2, static_cast<u16>(split_index));

            if (frame.index < split_index) {
                dx_insert_entry(node, dx_node_count_offset, split_index, frame.index + 1,
                                split.key, split.block);
                store16(node + dx_node_count_offset + 2,
                        static_cast<u16>(split_index + 1));
            }

            if (frame.index >= split_index) {
                dx_insert_entry(fresh, dx_node_count_offset, other_count,
                                frame.index - split_index + 1, split.key, split.block);
                store16(fresh + dx_node_count_offset + 2,
                        static_cast<u16>(other_count + 1));
            }

            const u32 node_count =
                frame.index < split_index ? split_index + 1 : split_index;
            const u32 fresh_count =
                frame.index >= split_index ? other_count + 1 : other_count;

            zero_dx_unused(node, dx_node_count_offset, node_count, g.node_limit);
            finish_dx_tail(v, dir, node, dx_node_count_offset, g.node_limit, node_count);
            zero_dx_unused(fresh, dx_node_count_offset, fresh_count, g.node_limit);
            finish_dx_tail(v, dir, fresh, dx_node_count_offset, g.node_limit,
                           fresh_count);

            if (!v.write_block(new_physical, fresh))
                return -EIO;

            if (!write_index_block(v, dir, frame.logical, node))
                return -EIO;

            up.key   = separator;
            up.block = new_logical;

            return 0;
        }

        core::task<long> split_dx_node_async(volume& v, space& alloc, inode_record& dir,
                                             const dx_geometry& g, const dx_frame& frame,
                                             const dx_split& split, dx_split& up,
                                             core::cltoken token) {
            u8 node[4096];

            if (!task_ok(
                    co_await read_index_block_async(v, dir, frame.logical, node, token)))
                co_return -EIO;

            const u32 count = load16(node + dx_node_count_offset + 2);
            const u32 limit = load16(node + dx_node_count_offset);

            if (count != frame.count || limit != frame.limit || count < 2)
                co_return count < 2 ? -ENOSPC : -EIO;

            const u32 split_index = count / 2;
            const u32 other_count = count - split_index;
            const u32 separator =
                dx_key(node, dx_node_count_offset, split_index) & ~u32{1};
            const u32 first_child = dx_child(node, dx_node_count_offset, split_index);

            u32 new_logical  = 0;
            u64 new_physical = 0;

            if (!task_ok(co_await append_dx_block_async(v, alloc, dir, new_logical,
                                                        new_physical, token)))
                co_return -ENOSPC;

            u8 fresh[4096];

            clear_bytes(fresh, g.block_size);

            store32(fresh, 0);
            store16(fresh + 4, static_cast<u16>(g.block_size));

            fresh[6] = 0;
            fresh[7] = 0;

            store16(fresh + dx_node_count_offset, static_cast<u16>(g.node_limit));
            store16(fresh + dx_node_count_offset + 2, static_cast<u16>(other_count));
            store32(fresh + dx_node_count_offset + 4, first_child);

            for (u32 i = 1; i < other_count; ++i) {
                const u32 source =
                    dx_node_count_offset + (split_index + i) * dx_entry_size;

                store32(fresh + dx_node_count_offset + i * dx_entry_size,
                        load32(node + source));
                store32(fresh + dx_node_count_offset + i * dx_entry_size + 4,
                        load32(node + source + 4));
            }

            store16(node + dx_node_count_offset + 2, static_cast<u16>(split_index));

            if (frame.index < split_index) {
                dx_insert_entry(node, dx_node_count_offset, split_index, frame.index + 1,
                                split.key, split.block);
                store16(node + dx_node_count_offset + 2,
                        static_cast<u16>(split_index + 1));
            }

            if (frame.index >= split_index) {
                dx_insert_entry(fresh, dx_node_count_offset, other_count,
                                frame.index - split_index + 1, split.key, split.block);
                store16(fresh + dx_node_count_offset + 2,
                        static_cast<u16>(other_count + 1));
            }

            const u32 node_count =
                frame.index < split_index ? split_index + 1 : split_index;
            const u32 fresh_count =
                frame.index >= split_index ? other_count + 1 : other_count;

            zero_dx_unused(node, dx_node_count_offset, node_count, g.node_limit);
            finish_dx_tail(v, dir, node, dx_node_count_offset, g.node_limit, node_count);
            zero_dx_unused(fresh, dx_node_count_offset, fresh_count, g.node_limit);
            finish_dx_tail(v, dir, fresh, dx_node_count_offset, g.node_limit,
                           fresh_count);

            if (!task_ok(co_await v.write_block_async(new_physical, fresh, token)))
                co_return -EIO;

            if (!task_ok(
                    co_await write_index_block_async(v, dir, frame.logical, node, token)))
                co_return -EIO;

            up.key   = separator;
            up.block = new_logical;

            co_return 0;
        }

        bool discard_split_blocks(volume& v, space& alloc, inode_record& dir,
                                  u64 original_size) {
            if (dir.size() <= original_size)
                return true;

            if (!extent::truncate(v, alloc, dir, original_size)) {
                v.mark_failed();

                return false;
            }

            return true;
        }

        core::task<bool> discard_split_blocks_async(volume& v, space& alloc,
                                                    inode_record& dir, u64 original_size,
                                                    core::cltoken token) {
            if (dir.size() <= original_size)
                co_return true;

            if (!task_ok(co_await extent::truncate_async(v, alloc, dir, original_size,
                                                         token))) {
                v.mark_failed();

                co_return false;
            }

            co_return true;
        }

        long insert_dx_key(volume& v, space& alloc, inode_record& dir,
                           const dx_geometry& g, const dx_frame* frames, u8 depth,
                           dx_split split, u64 original_size) {
            bool may_reclaim = true;

            for (i32 level = depth; level >= 0; --level) {
                const dx_frame& frame = frames[level];

                if (frame.count < frame.limit) {
                    const long rc = insert_index_entry(v, dir, frame, level == 0,
                                                       frame.index + 1, split);
                    if (rc < 0) {
                        if (may_reclaim)
                            (void) discard_split_blocks(v, alloc, dir, original_size);

                        v.mark_failed();

                        return rc;
                    }

                    return 0;
                }

                if (level == 0) {
                    if (depth >= max_index_depth(v)) {
                        if (may_reclaim)
                            (void) discard_split_blocks(v, alloc, dir, original_size);

                        v.mark_failed();

                        return -ENOSPC;
                    }

                    const long rc =
                        grow_root(v, alloc, dir, g, frame, depth, frame.index + 1, split);
                    if (rc < 0) {
                        if (may_reclaim)
                            (void) discard_split_blocks(v, alloc, dir, original_size);

                        v.mark_failed();

                        return rc;
                    }

                    return 0;
                }

                dx_split up{};

                const long rc = split_dx_node(v, alloc, dir, g, frame, split, up);

                if (rc < 0) {
                    if (may_reclaim)
                        (void) discard_split_blocks(v, alloc, dir, original_size);

                    v.mark_failed();

                    return rc;
                }

                may_reclaim = false;
                split       = up;
            }

            if (may_reclaim)
                (void) discard_split_blocks(v, alloc, dir, original_size);

            v.mark_failed();

            return -EIO;
        }

        core::task<long> insert_dx_key_async(volume& v, space& alloc, inode_record& dir,
                                             const dx_geometry& g, const dx_frame* frames,
                                             u8 depth, dx_split split, u64 original_size,
                                             core::cltoken token) {
            bool may_reclaim = true;

            for (i32 level = depth; level >= 0; --level) {
                const dx_frame& frame = frames[level];

                if (frame.count < frame.limit) {
                    const long rc = task_code(co_await insert_index_entry_async(
                        v, dir, frame, level == 0, frame.index + 1, split, token));
                    if (rc < 0) {
                        if (may_reclaim)
                            (void) co_await discard_split_blocks_async(
                                v, alloc, dir, original_size, token);

                        v.mark_failed();

                        co_return rc;
                    }

                    co_return 0;
                }

                if (level == 0) {
                    if (depth >= max_index_depth(v)) {
                        if (may_reclaim)
                            (void) co_await discard_split_blocks_async(
                                v, alloc, dir, original_size, token);

                        v.mark_failed();

                        co_return -ENOSPC;
                    }

                    const long rc = task_code(co_await grow_root_async(
                        v, alloc, dir, g, frame, depth, frame.index + 1, split, token));
                    if (rc < 0) {
                        if (may_reclaim)
                            (void) co_await discard_split_blocks_async(
                                v, alloc, dir, original_size, token);

                        v.mark_failed();

                        co_return rc;
                    }

                    co_return 0;
                }

                dx_split up{};

                const long rc = task_code(co_await split_dx_node_async(
                    v, alloc, dir, g, frame, split, up, token));

                if (rc < 0) {
                    if (may_reclaim)
                        (void) co_await discard_split_blocks_async(v, alloc, dir,
                                                                   original_size, token);

                    v.mark_failed();

                    co_return rc;
                }

                may_reclaim = false;
                split       = up;
            }

            if (may_reclaim)
                (void) co_await discard_split_blocks_async(v, alloc, dir, original_size,
                                                           token);

            v.mark_failed();

            co_return -EIO;
        }

        long add_indexed(volume& v, space& alloc, inode_record& dir, const char* name,
                         u8 length, u32 inode, u8 type) {
            dx_geometry g = make_dx_geometry(v);
            dx_frame    frames[dx_max_frames]{};

            u8  depth = 0;
            u32 leaf  = 0;
            u32 hash  = 0;

            const long probe =
                dx_probe(v, dir, g, name, length, frames, depth, leaf, hash);

            if (probe == -EOPNOTSUPP) {
#if !defined(ASTIA_HOST_TEST)
                logs::error("directory hash version %u is unsupported",
                            static_cast<unsigned>(g.hash_version));
#endif

                return probe;
            }

            if (probe < 0)
                return probe;

            const long inserted =
                try_insert_dx_leaf(v, dir, g, leaf, frames[depth].lower,
                                   frames[depth].upper, name, length, inode, type);
            if (inserted != 1)
                return inserted;

            dx_split split{};

            const u64 original_size = dir.size();

            const long rc = split_dx_leaf(v, alloc, dir, g, leaf, hash, name, length,
                                          inode, type, split);

            if (rc < 0) {
                if (dir.size() > original_size) {
                    (void) discard_split_blocks(v, alloc, dir, original_size);
                    v.mark_failed();
                }

                return rc;
            }

            return insert_dx_key(v, alloc, dir, g, frames, depth, split, original_size);
        }

        core::task<long> add_linear_async(volume& v, space& alloc, inode_record& dir,
                                          const char* name, u8 length, u32 inode, u8 type,
                                          core::cltoken token) {
            const u32 block_size = v.block_size();
            const u32 usable     = usable_bytes(v);

            if (block_size == 0 || dir.size() % block_size != 0)
                co_return -EINVAL;

            if (usable < 8)
                co_return -EOPNOTSUPP;

            const u32 needed = 8 + round_up4(length);
            const u64 count  = dir.size() / block_size;

            u8 block[4096];

            for (u64 logical = 0; logical < count; ++logical) {
                u64 physical = 0;

                if (!task_ok(co_await extent::map_async(v, dir, static_cast<u32>(logical),
                                                        physical, token)))
                    co_return -EIO;

                if (physical == 0)
                    continue;

                if (!task_ok(co_await v.read_block_async(physical, block, token)))
                    co_return -EIO;

                walker      scan(block, usable);
                dirent_view entry{};

                u32  split_offset = 0;
                u16  split_rec    = 0;
                u32  split_min    = 0;
                bool split        = false;
                bool split_free   = false;

                while (scan.next(entry)) {
                    if (entry.inode != 0 &&
                        name_matches(entry.name, entry.name_len, name, length))
                        co_return -EEXIST;

                    const u32 minimum =
                        entry.inode == 0 ? 8 : 8 + round_up4(entry.name_len);

                    if (!split && entry.rec_len >= needed + minimum) {
                        split_offset = entry.offset;
                        split_rec    = entry.rec_len;
                        split_min    = minimum;
                        split        = true;
                        split_free   = entry.inode == 0;
                    }
                }

                if (!scan.valid())
                    co_return -EIO;

                if (!split)
                    continue;

                if (split_free) {
                    store_entry(block, split_offset, inode, type,
                                static_cast<u16>(needed), name, length);
                    store_entry(block, split_offset + needed, 0, 0,
                                static_cast<u16>(split_rec - needed), nullptr, 0);
                }
                else {
                    store16(block + split_offset + 4, static_cast<u16>(split_min));
                    store_entry(block, split_offset + split_min, inode, type,
                                static_cast<u16>(split_rec - split_min), name, length);
                }

                directory::finish_block(v, dir, block);

                if (!task_ok(co_await v.write_block_async(physical, block, token)))
                    co_return -EIO;

                co_return 0;
            }

            if (dir.size() == 0)
                co_return -EINVAL;

            const u64 logical = dir.size() / block_size;

            if (logical > ~u32{0})
                co_return -ENOSPC;

            u64 physical = 0;

            if (!task_ok(co_await extent::map_or_alloc_async(
                    v, alloc, dir, static_cast<u32>(logical), physical, token)))
                co_return -ENOSPC;

            clear_bytes(block, block_size);

            store_entry(block, 0, inode, type, static_cast<u16>(needed), name, length);
            store_entry(block, needed, 0, 0, static_cast<u16>(usable - needed), nullptr,
                        0);

            directory::finish_block(v, dir, block);

            if (!task_ok(co_await v.write_block_async(physical, block, token)))
                co_return -EIO;

            dir.set_size(dir.size() + block_size);

            co_return 0;
        }

        // HTree insertion still runs the synchronous split/insert helpers;
        // indexing a directory is a rarer, larger edit than the linear case.
        core::task<long> add_indexed_async(volume& v, space& alloc, inode_record& dir,
                                           const char* name, u8 length, u32 inode,
                                           u8 type, core::cltoken token) {
            dx_geometry g = make_dx_geometry(v);
            dx_frame    frames[dx_max_frames]{};

            u8  depth = 0;
            u32 leaf  = 0;
            u32 hash  = 0;

            const long probe = task_code(co_await dx_probe_async(
                v, dir, g, name, length, frames, depth, leaf, hash, token));

            if (probe == -EOPNOTSUPP) {
#if !defined(ASTIA_HOST_TEST)
                logs::error("directory hash version %u is unsupported",
                            static_cast<unsigned>(g.hash_version));
#endif

                co_return probe;
            }

            if (probe < 0)
                co_return probe;

            const long inserted = task_code(co_await try_insert_dx_leaf_async(
                v, dir, g, leaf, frames[depth].lower, frames[depth].upper, name, length,
                inode, type, token));
            if (inserted != 1)
                co_return inserted;

            dx_split split{};

            const u64 original_size = dir.size();

            const long rc = task_code(co_await split_dx_leaf_async(
                v, alloc, dir, g, leaf, hash, name, length, inode, type, split, token));

            if (rc < 0) {
                if (dir.size() > original_size) {
                    (void) co_await discard_split_blocks_async(v, alloc, dir,
                                                               original_size, token);
                    v.mark_failed();
                }

                co_return rc;
            }

            co_return task_code(co_await insert_dx_key_async(
                v, alloc, dir, g, frames, depth, split, original_size, token));
        }

        long add_linear(volume& v, space& alloc, inode_record& dir, const char* name,
                        u8 length, u32 inode, u8 type) {
            const u32 block_size = v.block_size();
            const u32 usable     = usable_bytes(v);

            if (block_size == 0 || dir.size() % block_size != 0)
                return -EINVAL;

            if (usable < 8)
                return -EOPNOTSUPP;

            const u32 needed = 8 + round_up4(length);
            const u64 count  = dir.size() / block_size;

            u8 block[4096];

            for (u64 logical = 0; logical < count; ++logical) {
                u64 physical = 0;

                if (!extent::map(v, dir, static_cast<u32>(logical), physical))
                    return -EIO;

                if (physical == 0)
                    continue;

                if (!v.read_block(physical, block))
                    return -EIO;

                walker      scan(block, usable);
                dirent_view entry{};

                u32  split_offset = 0;
                u16  split_rec    = 0;
                u32  split_min    = 0;
                bool split        = false;
                bool split_free   = false;

                while (scan.next(entry)) {
                    if (entry.inode != 0 &&
                        name_matches(entry.name, entry.name_len, name, length))
                        return -EEXIST;

                    const u32 minimum =
                        entry.inode == 0 ? 8 : 8 + round_up4(entry.name_len);

                    if (!split && entry.rec_len >= needed + minimum) {
                        split_offset = entry.offset;
                        split_rec    = entry.rec_len;
                        split_min    = minimum;
                        split        = true;
                        split_free   = entry.inode == 0;
                    }
                }

                if (!scan.valid())
                    return -EIO;

                if (!split)
                    continue;

                if (split_free) {
                    store_entry(block, split_offset, inode, type,
                                static_cast<u16>(needed), name, length);
                    store_entry(block, split_offset + needed, 0, 0,
                                static_cast<u16>(split_rec - needed), nullptr, 0);
                }
                else {
                    store16(block + split_offset + 4, static_cast<u16>(split_min));
                    store_entry(block, split_offset + split_min, inode, type,
                                static_cast<u16>(split_rec - split_min), name, length);
                }

                directory::finish_block(v, dir, block);

                if (!v.write_block(physical, block))
                    return -EIO;

                return 0;
            }

            if (dir.size() == 0)
                return -EINVAL;

            const u64 logical = dir.size() / block_size;

            if (logical > ~u32{0})
                return -ENOSPC;

            u64 physical = 0;

            if (!extent::map_or_alloc(v, alloc, dir, static_cast<u32>(logical), physical))
                return -ENOSPC;

            clear_bytes(block, block_size);

            store_entry(block, 0, inode, type, static_cast<u16>(needed), name, length);
            store_entry(block, needed, 0, 0, static_cast<u16>(usable - needed), nullptr,
                        0);

            directory::finish_block(v, dir, block);

            if (!v.write_block(physical, block))
                return -EIO;

            dir.set_size(dir.size() + block_size);

            return 0;
        }
    } // namespace

    void directory::finish_block(volume& v, const inode_record& dir, u8* block) {
        if (!v.metadata_csum())
            return;

        const u32 usable = usable_bytes(v);

        store32(block + usable, 0);
        store16(block + usable + 4, 12);

        block[usable + 6] = 0;
        block[usable + 7] = dirent_checksum_type;

        u8 number[4];
        u8 generation[4];

        store32(number, dir.number);
        store32(generation, dir.generation());

        u32 value = crc32c(v.checksum_seed(), number, sizeof number);

        value = crc32c(value, generation, sizeof generation);
        value = crc32c(value, block, v.block_size() - dirent_tail_size);

        store32(block + usable + 8, value);
    }

    bool directory::iterate(volume& v, const inode_record& dir, visit_fn fn,
                            void* context) {
        if (fn == nullptr || !dir.is_directory())
            return false;

        const bool filetype = v.has_filetype_feature();

        if (dir.is_inline()) {
            constexpr u32 inline_block_bytes = 56;

            u32 offset = 0;
            u32 size   = 0;

            if (!dir.inline_system_data(offset, size))
                return false;

            const region_scan first = scan_region(
                dir.block_area() + 4, inline_block_bytes, filetype, fn, context);

            if (first == region_scan::stopped)
                return true;

            if (first == region_scan::invalid)
                return false;

            if (size == 0)
                return true;

            const region_scan second =
                scan_region(dir.raw + offset, size, filetype, fn, context);

            return second != region_scan::invalid;
        }

        const u32 block_size = v.block_size();
        const u64 count =
            dir.size() / block_size + (dir.size() % block_size != 0 ? 1 : 0);

        if (count > v.blocks_count())
            return false;

        u8 block[4096];

        for (u64 logical = 0; logical < count; ++logical) {
            u64 physical = 0;

            if (!extent::map(v, dir, static_cast<u32>(logical), physical))
                return false;

            if (physical == 0)
                continue;

            if (!v.read_block(physical, block))
                return false;

            if (is_indexed(dir) && logical == 0)
                continue;

            if (is_indexed(dir) && is_index_block(block, block_size))
                continue;

            if (!verify_block(v, dir, block))
                return false;

            const region_scan state =
                scan_region(block, usable_bytes(v), filetype, fn, context);

            if (state == region_scan::stopped)
                return true;

            if (state == region_scan::invalid)
                return false;
        }

        return true;
    }

    bool directory::find(volume& v, const inode_record& dir, const char* name, u32& inode,
                         u8& type) {
        u8 length = 0;

        inode = 0;
        type  = 0;

        if (!measure_name(name, length))
            return false;

        if (!dir.is_inline() && is_indexed(dir) &&
            find_indexed(v, dir, name, length, inode, type))
            return true;

        lookup_state state{name, length, 0, 0, false};

        if (!iterate(v, dir, lookup_visit, &state) || !state.found)
            return false;

        inode = state.inode;
        type  = state.type;

        return true;
    }

    namespace {
        struct nth_entry_state {
            u64   index;
            u64   seen;
            char* name;
            u32   capacity;
            u32   inode;
            u8    type;
            long  result;
        };

        bool nth_entry_visit(void* context, const dirent_view& entry) {
            auto& state = *static_cast<nth_entry_state*>(context);

            if (state.seen++ != state.index)
                return true;

            if (static_cast<u32>(entry.name_len) + 1 > state.capacity) {
                state.result = -ENAMETOOLONG;

                return false;
            }

            for (u32 i = 0; i < entry.name_len; ++i) {
                state.name[i] = static_cast<char>(entry.name[i]);
            }

            state.name[entry.name_len] = '\0';
            state.inode                = entry.inode;
            state.type                 = entry.type;
            state.result               = 1;

            return false;
        }
    } // namespace

    core::task<long> directory::read_at_async(volume& v, const inode_record& dir,
                                              u64 index, char* name, u32 capacity,
                                              u32& inode, u8& type, core::cltoken token) {
        if (!dir.is_directory() || name == nullptr || capacity == 0)
            co_return -EINVAL;

        nth_entry_state state{index, 0, name, capacity, 0, 0, 0};

        if (dir.is_inline()) {
            if (!iterate(v, dir, nth_entry_visit, &state))
                co_return state.result != 0 ? state.result : -EIO;

            inode = state.inode;
            type  = state.type;

            co_return state.result;
        }

        const bool filetype   = v.has_filetype_feature();
        const u32  block_size = v.block_size();
        const u32  usable     = usable_bytes(v);
        const u64  count =
            dir.size() / block_size + (dir.size() % block_size != 0 ? 1 : 0);

        if (count > v.blocks_count())
            co_return -EIO;

        u8 block[4096];

        for (u64 logical = 0; logical < count; ++logical) {
            u64 physical = 0;

            if (!task_ok(co_await extent::map_async(v, dir, static_cast<u32>(logical),
                                                    physical, token)))
                co_return -EIO;

            if (physical == 0)
                continue;

            if (!task_ok(co_await v.read_block_async(physical, block, token)))
                co_return -EIO;

            if (is_indexed(dir) && logical == 0)
                continue;

            if (is_indexed(dir) && is_index_block(block, block_size))
                continue;

            if (!verify_block(v, dir, block))
                co_return -EIO;

            const region_scan scan =
                scan_region(block, usable, filetype, nth_entry_visit, &state);

            if (state.result != 0) {
                inode = state.inode;
                type  = state.type;

                co_return state.result;
            }

            if (scan == region_scan::invalid)
                co_return -EIO;
        }

        inode = state.inode;
        type  = state.type;

        co_return 0;
    }

    core::task<bool> directory::find_async(volume& v, const inode_record& dir,
                                           const char* name, u32& inode, u8& type,
                                           core::cltoken token) {
        u8 length = 0;

        inode = 0;
        type  = 0;

        if (!measure_name(name, length))
            co_return false;

        // Inline directory data lives in the inode itself; there is nothing
        // to await, so the synchronous scan is already the async form.
        if (dir.is_inline())
            co_return find(v, dir, name, inode, type);

        if (is_indexed(dir) && task_ok(co_await find_indexed_async(v, dir, name, length,
                                                                   inode, type, token)))
            co_return true;

        const bool filetype   = v.has_filetype_feature();
        const u32  block_size = v.block_size();
        const u32  usable     = usable_bytes(v);
        const u64  count =
            dir.size() / block_size + (dir.size() % block_size != 0 ? 1 : 0);

        if (count > v.blocks_count())
            co_return false;

        lookup_state state{name, length, 0, 0, false};

        u8 block[4096];

        for (u64 logical = 0; logical < count; ++logical) {
            u64 physical = 0;

            if (!task_ok(co_await extent::map_async(v, dir, static_cast<u32>(logical),
                                                    physical, token)))
                co_return false;

            if (physical == 0)
                continue;

            if (!task_ok(co_await v.read_block_async(physical, block, token)))
                co_return false;

            if (is_indexed(dir) && logical == 0)
                continue;

            if (is_indexed(dir) && is_index_block(block, block_size))
                continue;

            if (!verify_block(v, dir, block))
                co_return false;

            const region_scan scan =
                scan_region(block, usable, filetype, lookup_visit, &state);

            if (scan == region_scan::stopped)
                break;

            if (scan == region_scan::invalid)
                co_return false;
        }

        if (!state.found)
            co_return false;

        inode = state.inode;
        type  = state.type;

        co_return true;
    }

    core::task<bool> directory::parent_inode_async(volume& v, const inode_record& dir,
                                                   u32& inode, core::cltoken token) {
        inode = 0;

        if (!dir.is_directory())
            co_return false;

        if (dir.is_inline()) {
            inode = dir.inline_parent();

            co_return inode != 0;
        }

        u64 physical = 0;

        if (!task_ok(co_await extent::map_async(v, dir, 0, physical, token)) ||
            physical == 0)
            co_return false;

        u8 block[4096]{};

        if (!task_ok(co_await v.read_block_async(physical, block, token)))
            co_return false;

        bool valid = false;

        if ((dir.flags() & inode_index) != 0) {
            const u32 block_size = v.block_size();

            valid = block_size >= 0x40 && load32(block) == dir.number &&
                    load16(block + 4) == 12 && block[6] == 1 && block[8] == '.' &&
                    load32(block + 0x0C) != 0 &&
                    load16(block + 0x10) == block_size - 12 && block[0x12] == 2 &&
                    block[0x14] == '.';

            if (valid && v.metadata_csum()) {
                const u32 limit        = load16(block + 0x20);
                const u32 count        = load16(block + 0x22);
                const u32 count_offset = 0x20;

                valid = count >= 1 && count <= limit &&
                        limit <= (block_size - count_offset - 8) / 8 &&
                        count_offset + limit * 8 + 8 == block_size;

                if (valid) {
                    const u32 tail_offset = count_offset + limit * 8;
                    u8        tail[8]{};

                    for (u32 i = 0; i < 8; ++i) {
                        tail[i] = block[tail_offset + i];
                    }

                    const u32 expected = load32(tail + 4);

                    for (u32 i = 4; i < 8; ++i) {
                        tail[i] = 0;
                    }

                    u8 number[4];
                    u8 generation[4];

                    store32(number, dir.number);
                    store32(generation, dir.generation());

                    u32 value = crc32c(v.checksum_seed(), number, sizeof number);

                    value = crc32c(value, generation, sizeof generation);
                    value = crc32c(value, block, count_offset + count * 8);
                    value = crc32c(value, tail, sizeof tail);

                    valid = value == expected;
                }
            }
        }
        else {
            valid = verify_block(v, dir, block);
        }

        if (!valid)
            co_return false;

        inode = load32(block + 0x0C);

        co_return inode != 0;
    }

    bool directory::parent_inode(volume& v, const inode_record& dir, u32& inode) {
        inode = 0;

        if (!dir.is_directory())
            return false;

        if (dir.is_inline()) {
            inode = dir.inline_parent();

            return inode != 0;
        }

        u64 physical = 0;

        if (!extent::map(v, dir, 0, physical) || physical == 0)
            return false;

        u8 block[4096]{};

        if (!v.read_block(physical, block))
            return false;

        bool valid = false;

        if ((dir.flags() & inode_index) != 0) {
            // The HTree root stores "." and ".." in the first two dirents and
            // a dx_tail checksum (8 bytes) instead of a dirent tail.
            const u32 block_size = v.block_size();

            valid = block_size >= 0x40 && load32(block) == dir.number &&
                    load16(block + 4) == 12 && block[6] == 1 && block[8] == '.' &&
                    load32(block + 0x0C) != 0 &&
                    load16(block + 0x10) == block_size - 12 && block[0x12] == 2 &&
                    block[0x14] == '.';

            if (valid && v.metadata_csum()) {
                const u32 limit        = load16(block + 0x20);
                const u32 count        = load16(block + 0x22);
                const u32 count_offset = 0x20;

                valid = count >= 1 && count <= limit &&
                        limit <= (block_size - count_offset - 8) / 8 &&
                        count_offset + limit * 8 + 8 == block_size;

                if (valid) {
                    const u32 tail_offset = count_offset + limit * 8;
                    u8        tail[8]{};

                    for (u32 i = 0; i < 8; ++i) {
                        tail[i] = block[tail_offset + i];
                    }

                    const u32 expected = load32(tail + 4);

                    for (u32 i = 4; i < 8; ++i) {
                        tail[i] = 0;
                    }

                    u8 number[4];
                    u8 generation[4];

                    store32(number, dir.number);
                    store32(generation, dir.generation());

                    u32 value = crc32c(v.checksum_seed(), number, sizeof number);

                    value = crc32c(value, generation, sizeof generation);
                    value = crc32c(value, block, count_offset + count * 8);
                    value = crc32c(value, tail, sizeof tail);

                    valid = value == expected;
                }
            }
        }
        else {
            valid = verify_block(v, dir, block);
        }

        if (!valid)
            return false;

        const u32 scan_bytes =
            (dir.flags() & inode_index) != 0 ? v.block_size() : usable_bytes(v);

        walker      scan(block, scan_bytes, v.has_filetype_feature());
        dirent_view entry{};

        while (scan.next(entry)) {
            if (name_is_parent(entry)) {
                if (entry.inode == 0)
                    return false;

                inode = entry.inode;

                return true;
            }
        }

        return false;
    }

    long directory::add(volume& v, space& alloc, inode_record& dir, const char* name,
                        u32 inode, u8 type) {
        u8 length = 0;

        if (!v.writable())
            return -EROFS;

        if (!dir.is_directory() || inode == 0 || !measure_name(name, length))
            return -EINVAL;

        if ((dir.flags() & inode_inline_data) != 0)
            return -EOPNOTSUPP;

        if (v.block_size() == 0 || dir.size() % v.block_size() != 0)
            return -EINVAL;

        if (is_indexed(dir))
            return add_indexed(v, alloc, dir, name, length, inode, type);

        return add_linear(v, alloc, dir, name, length, inode, type);
    }

    long directory::remove(volume& v, space& alloc, inode_record& dir, const char* name,
                           u32& inode_out) {
        (void) alloc;

        u8 length = 0;

        inode_out = 0;

        if (!v.writable())
            return -EROFS;

        if (!dir.is_directory() || !measure_name(name, length))
            return -EINVAL;

        if ((dir.flags() & inode_inline_data) != 0)
            return -EOPNOTSUPP;

        if ((length == 1 && name[0] == '.') ||
            (length == 2 && name[0] == '.' && name[1] == '.'))
            return -EINVAL;

        const u32 block_size = v.block_size();
        const u32 usable     = usable_bytes(v);

        if (block_size == 0 || dir.size() % block_size != 0)
            return -EINVAL;

        const u64 count = dir.size() / block_size;

        u8 block[4096];

        for (u64 logical = 0; logical < count; ++logical) {
            u64 physical = 0;

            if (!extent::map(v, dir, static_cast<u32>(logical), physical))
                return -EIO;

            if (physical == 0)
                continue;

            if (is_indexed(dir) && logical == 0)
                continue;

            if (!v.read_block(physical, block))
                return -EIO;

            if (is_indexed(dir) && is_index_block(block, block_size))
                continue;

            walker      scan(block, usable);
            dirent_view entry{};

            bool have_previous    = false;
            u32  previous_offset  = 0;
            u16  previous_rec_len = 0;

            while (scan.next(entry)) {
                if (entry.inode != 0 &&
                    name_matches(entry.name, entry.name_len, name, length)) {
                    if (entry.offset == 0) {
                        store32(block, 0);
                    }
                    else {
                        if (!have_previous)
                            return -EIO;

                        store16(block + previous_offset + 4,
                                static_cast<u16>(previous_rec_len + entry.rec_len));
                    }

                    directory::finish_block(v, dir, block);

                    if (!v.write_block(physical, block))
                        return -EIO;

                    inode_out = entry.inode;

                    return 0;
                }

                have_previous    = true;
                previous_offset  = entry.offset;
                previous_rec_len = entry.rec_len;
            }

            if (!scan.valid())
                return -EIO;
        }

        return -ENOENT;
    }

    bool directory::is_empty(volume& v, const inode_record& dir) {
        empty_state state{true};

        if (!iterate(v, dir, empty_visit, &state))
            return false;

        return state.empty;
    }

    core::task<long> directory::add_async(volume& v, space& alloc, inode_record& dir,
                                          const char* name, u32 inode, u8 type,
                                          core::cltoken token) {
        u8 length = 0;

        if (!v.writable())
            co_return -EROFS;

        if (!dir.is_directory() || inode == 0 || !measure_name(name, length))
            co_return -EINVAL;

        if ((dir.flags() & inode_inline_data) != 0)
            co_return -EOPNOTSUPP;

        if (v.block_size() == 0 || dir.size() % v.block_size() != 0)
            co_return -EINVAL;

        if (is_indexed(dir)) {
            auto result = co_await add_indexed_async(v, alloc, dir, name, length, inode,
                                                     type, token);

            co_return task_code(result);
        }

        auto result =
            co_await add_linear_async(v, alloc, dir, name, length, inode, type, token);

        co_return task_code(result);
    }

    core::task<long> directory::remove_async(volume& v, space& alloc, inode_record& dir,
                                             const char* name, u32& inode_out,
                                             core::cltoken token) {
        (void) alloc;

        u8 length = 0;

        inode_out = 0;

        if (!v.writable())
            co_return -EROFS;

        if (!dir.is_directory() || !measure_name(name, length))
            co_return -EINVAL;

        if ((dir.flags() & inode_inline_data) != 0)
            co_return -EOPNOTSUPP;

        if ((length == 1 && name[0] == '.') ||
            (length == 2 && name[0] == '.' && name[1] == '.'))
            co_return -EINVAL;

        const u32 block_size = v.block_size();
        const u32 usable     = usable_bytes(v);

        if (block_size == 0 || dir.size() % block_size != 0)
            co_return -EINVAL;

        const u64 count = dir.size() / block_size;

        u8 block[4096];

        for (u64 logical = 0; logical < count; ++logical) {
            u64 physical = 0;

            if (!task_ok(co_await extent::map_async(v, dir, static_cast<u32>(logical),
                                                    physical, token)))
                co_return -EIO;

            if (physical == 0)
                continue;

            if (is_indexed(dir) && logical == 0)
                continue;

            if (!task_ok(co_await v.read_block_async(physical, block, token)))
                co_return -EIO;

            if (is_indexed(dir) && is_index_block(block, block_size))
                continue;

            walker      scan(block, usable);
            dirent_view entry{};

            bool have_previous    = false;
            u32  previous_offset  = 0;
            u16  previous_rec_len = 0;

            while (scan.next(entry)) {
                if (entry.inode != 0 &&
                    name_matches(entry.name, entry.name_len, name, length)) {
                    if (entry.offset == 0) {
                        store32(block, 0);
                    }
                    else {
                        if (!have_previous)
                            co_return -EIO;

                        store16(block + previous_offset + 4,
                                static_cast<u16>(previous_rec_len + entry.rec_len));
                    }

                    directory::finish_block(v, dir, block);

                    if (!task_ok(co_await v.write_block_async(physical, block, token)))
                        co_return -EIO;

                    inode_out = entry.inode;

                    co_return 0;
                }

                have_previous    = true;
                previous_offset  = entry.offset;
                previous_rec_len = entry.rec_len;
            }

            if (!scan.valid())
                co_return -EIO;
        }

        co_return -ENOENT;
    }

    core::task<long> directory::initialize_async(volume& v, space& alloc,
                                                 inode_record& dir, u32 self, u32 parent,
                                                 core::cltoken token) {
        if (!v.writable())
            co_return -EROFS;

        if (!dir.is_directory() || self == 0 || parent == 0)
            co_return -EINVAL;

        if ((dir.flags() & inode_inline_data) != 0)
            co_return -EOPNOTSUPP;

        const u32 block_size = v.block_size();
        const u32 usable     = usable_bytes(v);

        if (block_size == 0 || usable <= 12)
            co_return -EINVAL;

        u64 physical = 0;

        if (!task_ok(
                co_await extent::map_or_alloc_async(v, alloc, dir, 0, physical, token)))
            co_return -ENOSPC;

        u8 block[4096];

        clear_bytes(block, block_size);

        store_entry(block, 0, self, dirent_directory, 12, ".", 1);
        store_entry(block, 12, parent, dirent_directory, static_cast<u16>(usable - 12),
                    "..", 2);

        directory::finish_block(v, dir, block);

        if (!task_ok(co_await v.write_block_async(physical, block, token)))
            co_return -EIO;

        dir.set_size(block_size);
        dir.set_links_count(2);

        co_return 0;
    }

    core::task<bool> directory::is_empty_async(volume& v, const inode_record& dir,
                                               core::cltoken token) {
        if (!dir.is_directory())
            co_return false;

        empty_state state{true};

        if (dir.is_inline())
            co_return iterate(v, dir, empty_visit, &state) && state.empty;

        const bool filetype   = v.has_filetype_feature();
        const u32  block_size = v.block_size();
        const u32  usable     = usable_bytes(v);
        const u64  count =
            dir.size() / block_size + (dir.size() % block_size != 0 ? 1 : 0);

        if (count > v.blocks_count())
            co_return false;

        u8 block[4096];

        for (u64 logical = 0; logical < count; ++logical) {
            u64 physical = 0;

            if (!task_ok(co_await extent::map_async(v, dir, static_cast<u32>(logical),
                                                    physical, token)))
                co_return false;

            if (physical == 0)
                continue;

            if (!task_ok(co_await v.read_block_async(physical, block, token)))
                co_return false;

            if (is_indexed(dir) && logical == 0)
                continue;

            if (is_indexed(dir) && is_index_block(block, block_size))
                continue;

            if (!verify_block(v, dir, block))
                co_return false;

            const region_scan scan =
                scan_region(block, usable, filetype, empty_visit, &state);

            if (scan == region_scan::invalid)
                co_return false;

            if (!state.empty)
                co_return false;
        }

        co_return true;
    }

    core::task<bool> directory::set_parent_async(volume& v, inode_record& dir, u32 parent,
                                                 core::cltoken token) {
        if (!v.writable() || !dir.is_directory() || parent == 0)
            co_return false;

        if ((dir.flags() & inode_inline_data) != 0)
            co_return false;

        u64 physical = 0;

        if (!task_ok(co_await extent::map_async(v, dir, 0, physical, token)) ||
            physical == 0)
            co_return false;

        u8 block[4096];

        if (!task_ok(co_await v.read_block_async(physical, block, token)))
            co_return false;

        const u32  block_size = v.block_size();
        const bool indexed    = is_indexed(dir);
        const u32  scan_bytes = indexed ? block_size : usable_bytes(v);
        const u16  parent_rec = load16(block + 0x10);

        if (block_size < 0x40 || load32(block) != dir.number || load16(block + 4) != 12 ||
            block[6] != 1 || block[8] != '.' || block[0x12] != 2 || block[0x14] != '.' ||
            block[0x15] != '.' || parent_rec < 12 || 12u + parent_rec > scan_bytes ||
            (indexed && parent_rec != block_size - 12))
            co_return false;

        store32(block + 0x0C, parent);

        if (indexed) {
            if (v.metadata_csum()) {
                const u32 count_offset = 0x20;
                const u32 limit        = load16(block + 0x20);
                const u32 count        = load16(block + 0x22);

                if (count < 1 || count > limit ||
                    limit > (block_size - count_offset - 8) / 8)
                    co_return false;

                const u32 tail_offset = count_offset + limit * 8;

                if (tail_offset + 8 != block_size)
                    co_return false;

                u8 tail[8]{};

                for (u32 i = 0; i < 8; ++i) {
                    tail[i] = block[tail_offset + i];
                }

                for (u32 i = 4; i < 8; ++i) {
                    tail[i] = 0;
                }

                u8 number[4];
                u8 generation[4];

                store32(number, dir.number);
                store32(generation, dir.generation());

                u32 value = crc32c(v.checksum_seed(), number, sizeof number);

                value = crc32c(value, generation, sizeof generation);
                value = crc32c(value, block, count_offset + count * 8);
                value = crc32c(value, tail, sizeof tail);

                store32(block + tail_offset + 4, value);
            }
        }
        else {
            directory::finish_block(v, dir, block);
        }

        co_return task_ok(co_await v.write_block_async(physical, block, token));
    }

    bool directory::set_parent(volume& v, inode_record& dir, u32 parent) {
        if (!v.writable() || !dir.is_directory() || parent == 0)
            return false;

        if ((dir.flags() & inode_inline_data) != 0)
            return false;

        u64 physical = 0;

        if (!extent::map(v, dir, 0, physical) || physical == 0)
            return false;

        u8 block[4096];

        if (!v.read_block(physical, block))
            return false;

        const u32  block_size = v.block_size();
        const bool indexed    = is_indexed(dir);
        const u32  scan_bytes = indexed ? block_size : usable_bytes(v);
        const u16  parent_rec = load16(block + 0x10);

        // "." and ".." occupy the first two dirents.  A linear directory may
        // have split ".." when an entry was added, so only the HTree root
        // keeps its block-spanning record.
        if (block_size < 0x40 || load32(block) != dir.number || load16(block + 4) != 12 ||
            block[6] != 1 || block[8] != '.' || block[0x12] != 2 || block[0x14] != '.' ||
            block[0x15] != '.' || parent_rec < 12 || 12u + parent_rec > scan_bytes ||
            (indexed && parent_rec != block_size - 12))
            return false;

        store32(block + 0x0C, parent);

        if (indexed) {
            if (v.metadata_csum()) {
                const u32 count_offset = 0x20;
                const u32 limit        = load16(block + 0x20);
                const u32 count        = load16(block + 0x22);

                if (count < 1 || count > limit ||
                    limit > (block_size - count_offset - 8) / 8)
                    return false;

                const u32 tail_offset = count_offset + limit * 8;

                if (tail_offset + 8 != block_size)
                    return false;

                u8 tail[8]{};

                for (u32 i = 0; i < 8; ++i) {
                    tail[i] = block[tail_offset + i];
                }

                for (u32 i = 4; i < 8; ++i) {
                    tail[i] = 0;
                }

                u8 number[4];
                u8 generation[4];

                store32(number, dir.number);
                store32(generation, dir.generation());

                u32 value = crc32c(v.checksum_seed(), number, sizeof number);

                value = crc32c(value, generation, sizeof generation);
                value = crc32c(value, block, count_offset + count * 8);
                value = crc32c(value, tail, sizeof tail);

                store32(block + tail_offset + 4, value);
            }
        }
        else {
            directory::finish_block(v, dir, block);
        }

        return v.write_block(physical, block);
    }

    long directory::initialize(volume& v, space& alloc, inode_record& dir, u32 self,
                               u32 parent) {
        if (!v.writable())
            return -EROFS;

        if (!dir.is_directory() || self == 0 || parent == 0)
            return -EINVAL;

        if ((dir.flags() & inode_inline_data) != 0)
            return -EOPNOTSUPP;

        const u32 block_size = v.block_size();
        const u32 usable     = usable_bytes(v);

        if (block_size == 0 || usable <= 12)
            return -EINVAL;

        u64 physical = 0;

        if (!extent::map_or_alloc(v, alloc, dir, 0, physical))
            return -ENOSPC;

        u8 block[4096];

        clear_bytes(block, block_size);

        store_entry(block, 0, self, dirent_directory, 12, ".", 1);
        store_entry(block, 12, parent, dirent_directory, static_cast<u16>(usable - 12),
                    "..", 2);

        directory::finish_block(v, dir, block);

        if (!v.write_block(physical, block))
            return -EIO;

        dir.set_size(block_size);
        dir.set_links_count(2);

        return 0;
    }

#if defined(ASTIA_EXT4_TEST_HOOKS)
    u64 directory_test_indexed_hits() {
        return indexed_lookup_hits;
    }

    void directory_test_reset_indexed_hits() {
        indexed_lookup_hits = 0;
    }
#endif
} // namespace astia::ext4
