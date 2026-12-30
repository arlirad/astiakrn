#include "extent.hpp"

#include "indirect.hpp"
#include "task_result.hpp"

namespace astia::ext4 {
    namespace {
        constexpr u16 extent_root_entries = 4;
        constexpr u16 extent_max_depth    = 5;
        constexpr u16 extent_max_length   = 32768;

        struct geometry {
            u32  block_size = 0;
            u32  seed       = 0;
            u16  node_max   = 0;
            bool csum       = false;
        };

        struct split_result {
            bool split = false;
            u64  block = 0;
            u32  key   = 0;
            u32  first = 0;
        };

        void copy_bytes(u8* destination, const u8* source, usz length) {
            for (usz i = 0; i < length; ++i) {
                destination[i] = source[i];
            }
        }

        geometry make_geometry(const volume& v) {
            geometry g;

            g.block_size = v.block_size();
            g.seed       = v.checksum_seed();
            g.csum       = v.metadata_csum();

            const u32 tail = g.csum ? 4 : 0;

            g.node_max = static_cast<u16>((g.block_size - 12 - tail) / 12);

            return g;
        }

        u32 extent_length(u16 encoded) {
            return encoded > extent_max_length ? encoded - extent_max_length : encoded;
        }

        u64 extent_start(const u8* entry) {
            return static_cast<u64>(load16(entry + 6)) << 32 | load32(entry + 8);
        }

        /// Physical block that starts the allocation unit containing `block`.
        u64 unit_first(const volume& v, u64 block) {
            const u32 unit  = v.allocation_unit();
            const u64 first = v.first_data_block();

            if (block < first || unit == 1)
                return block;

            return first + (block - first) / unit * unit;
        }

        bool same_unit(const volume& v, u64 left, u64 right) {
            return unit_first(v, left) == unit_first(v, right);
        }

        /// 512-byte sectors charged for one allocation unit.
        u64 unit_sectors(const volume& v) {
            return static_cast<u64>(v.block_size() / 512) * v.allocation_unit();
        }

        u64 index_child(const u8* entry) {
            return static_cast<u64>(load16(entry + 8)) << 32 | load32(entry + 4);
        }

        void store_extent(u8* entry, u32 logical, u32 length, u64 physical) {
            store32(entry, logical);
            store16(entry + 4, static_cast<u16>(length));
            store16(entry + 6, static_cast<u16>(physical >> 32));
            store32(entry + 8, static_cast<u32>(physical));
        }

        void store_index(u8* entry, u32 key, u64 child) {
            store32(entry, key);
            store32(entry + 4, static_cast<u32>(child));
            store16(entry + 8, static_cast<u16>(child >> 32));
            store16(entry + 10, 0);
        }

        const u8* node_entry(const u8* block, u16 index) {
            return block + 12 + static_cast<u32>(index) * 12;
        }

        u8* node_entry(u8* block, u16 index) {
            return block + 12 + static_cast<u32>(index) * 12;
        }

        bool read_header(const geometry& g, const u8* block, bool root, u16 depth,
                         u16& entries, u16& maximum) {
            if (load16(block) != extent_magic)
                return false;

            entries = load16(block + 2);
            maximum = load16(block + 4);

            if (load16(block + 6) != depth || depth > extent_max_depth)
                return false;

            if (maximum == 0 || entries > maximum)
                return false;

            const u16 capacity = root ? extent_root_entries : g.node_max;

            return maximum <= capacity;
        }

        bool verify_node_checksum(const geometry& g, const u8* block, u32 inode,
                                  u32 generation) {
            if (!g.csum)
                return true;

            u8 number_bytes[4];
            u8 generation_bytes[4];

            store32(number_bytes, inode);
            store32(generation_bytes, generation);

            u32 value = crc32c(g.seed, number_bytes, sizeof number_bytes);

            value = crc32c(value, generation_bytes, sizeof generation_bytes);
            value = crc32c(value, block, g.block_size - 4);

            return value == load32(block + g.block_size - 4);
        }

        void store_node_checksum(const geometry& g, u8* block, u32 inode,
                                 u32 generation) {
            if (!g.csum)
                return;

            u8 number_bytes[4];
            u8 generation_bytes[4];

            store32(number_bytes, inode);
            store32(generation_bytes, generation);

            u32 value = crc32c(g.seed, number_bytes, sizeof number_bytes);

            value = crc32c(value, generation_bytes, sizeof generation_bytes);
            value = crc32c(value, block, g.block_size - 4);

            store32(block + g.block_size - 4, value);
        }

        bool validate_leaf(volume& v, const u8* block, u16 entries, u32 minimum) {
            u64 previous_end = 0;

            for (u16 i = 0; i < entries; ++i) {
                const u8* entry = node_entry(block, i);

                const u32 first   = load32(entry);
                const u16 encoded = load16(entry + 4);
                const u32 length  = extent_length(encoded);

                if (length == 0)
                    return false;

                if (i == 0) {
                    if (first < minimum)
                        return false;
                }
                else if (static_cast<u64>(first) < previous_end) {
                    return false;
                }

                const u64 logical_end = static_cast<u64>(first) + length;

                if (logical_end > (u64{1} << 32))
                    return false;

                const u64 start        = extent_start(entry);
                const u64 physical_end = start + length;

                if (start == 0 || physical_end < start || physical_end > v.blocks_count())
                    return false;

                previous_end = logical_end;
            }

            return true;
        }

        bool locate_node(volume& v, const geometry& g, const inode_record& node,
                         const u8* block, bool root, u16 depth, u32 minimum, u32 logical,
                         u64& physical, bool& found) {
            u16 entries = 0;
            u16 maximum = 0;

            if (!read_header(g, block, root, depth, entries, maximum))
                return false;

            if (depth == 0) {
                if (!validate_leaf(v, block, entries, minimum))
                    return false;

                for (u16 i = 0; i < entries; ++i) {
                    const u8* entry = node_entry(block, i);

                    const u32 first   = load32(entry);
                    const u16 encoded = load16(entry + 4);
                    const u32 length  = extent_length(encoded);

                    if (logical >= first && logical - first < length) {
                        physical = encoded > extent_max_length
                                       ? 0
                                       : extent_start(entry) + (logical - first);

                        if (physical != 0 && physical >= v.blocks_count())
                            return false;

                        found = true;

                        return true;
                    }
                }

                physical = 0;
                found    = false;

                return true;
            }

            const u8* selected = nullptr;

            u32 previous = 0;

            for (u16 i = 0; i < entries; ++i) {
                const u8* entry = node_entry(block, i);

                const u32 first = load32(entry);
                const u64 child = index_child(entry);

                if (i == 0) {
                    if (first != minimum)
                        return false;
                }
                else if (first <= previous) {
                    return false;
                }

                if (load16(entry + 10) != 0 || child == 0 || child >= v.blocks_count())
                    return false;

                previous = first;

                if (first <= logical)
                    selected = entry;
            }

            if (selected == nullptr)
                return false;

            const u64 child     = index_child(selected);
            const u32 child_key = load32(selected);

            u8 buffer[4096];

            if (!v.read_block(child, buffer))
                return false;

            if (!verify_node_checksum(g, buffer, node.number, node.generation()))
                return false;

            return locate_node(v, g, node, buffer, false, static_cast<u16>(depth - 1),
                               child_key, logical, physical, found);
        }

        bool range_is_free(volume& v, const geometry& g, const inode_record& node,
                           const u8* block, bool root, u16 depth, u32 minimum,
                           u32 logical, u32 count, bool& free) {
            u16 entries = 0;
            u16 maximum = 0;

            if (!read_header(g, block, root, depth, entries, maximum))
                return false;

            const u64 end = static_cast<u64>(logical) + count;

            if (depth == 0) {
                if (!validate_leaf(v, block, entries, minimum))
                    return false;

                for (u16 i = 0; i < entries; ++i) {
                    const u8* entry = node_entry(block, i);

                    const u32 first = load32(entry);
                    const u32 len   = extent_length(load16(entry + 4));

                    if (first >= end)
                        break;

                    if (static_cast<u64>(first) + len > logical) {
                        free = false;

                        return true;
                    }
                }

                return true;
            }

            u32 previous = 0;

            for (u16 i = 0; i < entries; ++i) {
                const u8* entry = node_entry(block, i);

                const u32 first = load32(entry);
                const u64 child = index_child(entry);

                if (i == 0) {
                    if (first != minimum)
                        return false;
                }
                else if (first <= previous) {
                    return false;
                }

                if (load16(entry + 10) != 0 || child == 0 || child >= v.blocks_count())
                    return false;

                previous = first;
            }

            for (u16 i = 0; i < entries; ++i) {
                const u8* entry = node_entry(block, i);

                const u32 first = load32(entry);
                const u64 child = index_child(entry);

                const u64 child_end =
                    i + 1 < entries ? load32(node_entry(block, static_cast<u16>(i + 1)))
                                    : (u64{1} << 32);

                if (child_end <= logical)
                    continue;

                if (first >= end)
                    break;

                u8 buffer[4096];

                if (!v.read_block(child, buffer))
                    return false;

                if (!verify_node_checksum(g, buffer, node.number, node.generation()))
                    return false;

                if (!range_is_free(v, g, node, buffer, false, static_cast<u16>(depth - 1),
                                   first, logical, count, free))
                    return false;

                if (!free)
                    return true;
            }

            return true;
        }

        core::task<bool> locate_node_async(volume& v, const geometry& g,
                                           const inode_record& node, const u8* block,
                                           bool root, u16 depth, u32 minimum, u32 logical,
                                           u64& physical, bool& found,
                                           core::cltoken token) {
            u16 entries = 0;
            u16 maximum = 0;

            if (!read_header(g, block, root, depth, entries, maximum))
                co_return false;

            if (depth == 0) {
                if (!validate_leaf(v, block, entries, minimum))
                    co_return false;

                for (u16 i = 0; i < entries; ++i) {
                    const u8* entry = node_entry(block, i);

                    const u32 first   = load32(entry);
                    const u16 encoded = load16(entry + 4);
                    const u32 length  = extent_length(encoded);

                    if (logical >= first && logical - first < length) {
                        physical = encoded > extent_max_length
                                       ? 0
                                       : extent_start(entry) + (logical - first);

                        if (physical != 0 && physical >= v.blocks_count())
                            co_return false;

                        found = true;

                        co_return true;
                    }
                }

                physical = 0;
                found    = false;

                co_return true;
            }

            const u8* selected = nullptr;

            u32 previous = 0;

            for (u16 i = 0; i < entries; ++i) {
                const u8* entry = node_entry(block, i);

                const u32 first = load32(entry);
                const u64 child = index_child(entry);

                if (i == 0) {
                    if (first != minimum)
                        co_return false;
                }
                else if (first <= previous) {
                    co_return false;
                }

                if (load16(entry + 10) != 0 || child == 0 || child >= v.blocks_count())
                    co_return false;

                previous = first;

                if (first <= logical)
                    selected = entry;
            }

            if (selected == nullptr)
                co_return false;

            const u64 child     = index_child(selected);
            const u32 child_key = load32(selected);

            u8 buffer[4096];

            if (!task_ok(co_await v.read_block_async(child, buffer, token)))
                co_return false;

            if (!verify_node_checksum(g, buffer, node.number, node.generation()))
                co_return false;

            auto result = co_await locate_node_async(
                v, g, node, buffer, false, static_cast<u16>(depth - 1), child_key,
                logical, physical, found, token);

            co_return task_ok(result);
        }

        bool read_leaf(volume& v, inode_record& node, const geometry& g, u32 logical,
                       u8* scratch, u8*& leaf, bool& root, u64& block_number) {
            u8* block = node.block_area();

            u16  depth   = load16(block + 6);
            u16  entries = 0;
            u16  maximum = 0;
            bool is_root = true;
            u32  minimum = 0;

            if (!read_header(g, block, true, depth, entries, maximum))
                return false;

            while (depth > 0) {
                const u8* selected = nullptr;

                u32 previous = 0;

                for (u16 i = 0; i < entries; ++i) {
                    const u8* entry = node_entry(block, i);

                    const u32 first = load32(entry);
                    const u64 child = index_child(entry);

                    if (i == 0) {
                        if (first != minimum)
                            return false;
                    }
                    else if (first <= previous) {
                        return false;
                    }

                    if (load16(entry + 10) != 0 || child == 0 ||
                        child >= v.blocks_count())
                        return false;

                    previous = first;

                    if (first <= logical)
                        selected = entry;
                }

                if (selected == nullptr)
                    return false;

                const u64 child     = index_child(selected);
                const u32 child_key = load32(selected);

                if (!v.read_block(child, scratch))
                    return false;

                if (!verify_node_checksum(g, scratch, node.number, node.generation()))
                    return false;

                block        = scratch;
                block_number = child;
                is_root      = false;
                minimum      = child_key;

                --depth;

                if (!read_header(g, block, false, depth, entries, maximum))
                    return false;
            }

            if (!validate_leaf(v, block, entries, minimum))
                return false;

            leaf = block;
            root = is_root;

            return true;
        }

        bool insert_extent_entry(u8* block, u32 logical, u64 physical,
                                 u32 insert_length = 1) {
            const u16 entries = load16(block + 2);
            const u16 maximum = load16(block + 4);

            if (insert_length == 0 || insert_length > extent_max_length ||
                entries >= maximum)
                return false;

            const u64 end = static_cast<u64>(logical) + insert_length;

            if (end > (u64{1} << 32))
                return false;

            u16 position = 0;

            while (position < entries) {
                const u8* entry = node_entry(block, position);

                const u32 first  = load32(entry);
                const u32 length = extent_length(load16(entry + 4));

                if (length == 0)
                    return false;

                const u64 existing_end = static_cast<u64>(first) + length;

                if (static_cast<u64>(first) >= end)
                    break;

                if (static_cast<u64>(logical) < existing_end)
                    return false;

                ++position;
            }

            for (u16 i = entries; i > position; --i) {
                copy_bytes(node_entry(block, i), node_entry(block, i - 1), 12);
            }

            store_extent(node_entry(block, position), logical, insert_length, physical);
            store16(block + 2, static_cast<u16>(entries + 1));

            return true;
        }

        bool insert_index_entry(u8* block, u32 key, u64 child) {
            const u16 entries = load16(block + 2);
            const u16 maximum = load16(block + 4);

            if (entries >= maximum)
                return false;

            u16 position = 0;

            while (position < entries) {
                const u32 existing = load32(node_entry(block, position));
                if (existing == key)
                    return false;

                if (existing > key)
                    break;

                ++position;
            }

            for (u16 i = entries; i > position; --i) {
                copy_bytes(node_entry(block, i), node_entry(block, i - 1), 12);
            }

            store_index(node_entry(block, position), key, child);
            store16(block + 2, static_cast<u16>(entries + 1));

            return true;
        }

        core::task<bool> read_leaf_async(volume& v, inode_record& node, const geometry& g,
                                         u32 logical, u8* scratch, u8*& leaf, bool& root,
                                         u64& block_number, core::cltoken token) {
            u8* block = node.block_area();

            u16  depth   = load16(block + 6);
            u16  entries = 0;
            u16  maximum = 0;
            bool is_root = true;
            u32  minimum = 0;

            if (!read_header(g, block, true, depth, entries, maximum))
                co_return false;

            while (depth > 0) {
                const u8* selected = nullptr;

                u32 previous = 0;

                for (u16 i = 0; i < entries; ++i) {
                    const u8* entry = node_entry(block, i);

                    const u32 first = load32(entry);
                    const u64 child = index_child(entry);

                    if (i == 0) {
                        if (first != minimum)
                            co_return false;
                    }
                    else if (first <= previous) {
                        co_return false;
                    }

                    if (load16(entry + 10) != 0 || child == 0 ||
                        child >= v.blocks_count())
                        co_return false;

                    previous = first;

                    if (first <= logical)
                        selected = entry;
                }

                if (selected == nullptr)
                    co_return false;

                const u64 child     = index_child(selected);
                const u32 child_key = load32(selected);

                if (!task_ok(co_await v.read_block_async(child, scratch, token)))
                    co_return false;

                if (!verify_node_checksum(g, scratch, node.number, node.generation()))
                    co_return false;

                block        = scratch;
                block_number = child;
                is_root      = false;
                minimum      = child_key;

                --depth;

                if (!read_header(g, block, false, depth, entries, maximum))
                    co_return false;
            }

            if (!validate_leaf(v, block, entries, minimum))
                co_return false;

            leaf = block;
            root = is_root;

            co_return true;
        }

        class editor {
            public:
            editor(volume& v, inode_record& node, space& alloc)
                : _v(v), _node(node), _alloc(alloc), _g(make_geometry(v)),
                  _inode(node.number), _generation(node.generation()) {}

            u32 new_count() const {
                return _count;
            }

            bool insert(u32 logical, u64 physical) {
                u8* root = _node.block_area();

                u8 backup[60];

                copy_bytes(backup, root, sizeof backup);

                _count = 0;

                if (insert_impl(logical, physical))
                    return true;

                for (u32 i = _count; i != 0; --i) {
                    (void) _alloc.free_block(_new_blocks[i - 1]);
                }

                _count = 0;

                copy_bytes(root, backup, sizeof backup);

                return false;
            }

            bool insert_range(u32 logical, u64 physical, u32 length) {
                u8* root = _node.block_area();

                u8 backup[60];

                copy_bytes(backup, root, sizeof backup);

                _count = 0;

                if (insert_impl(logical, physical, length))
                    return true;

                for (u32 i = _count; i != 0; --i) {
                    (void) _alloc.free_block(_new_blocks[i - 1]);
                }

                _count = 0;

                copy_bytes(root, backup, sizeof backup);

                return false;
            }

            bool try_merge(u32 logical, u64 physical, bool& merged, u32 count = 1) {
                merged = false;

                u8 scratch[4096];

                u8* leaf = nullptr;

                bool leaf_root  = false;
                u64  leaf_block = 0;

                if (!read_leaf(_v, _node, _g, logical, scratch, leaf, leaf_root,
                               leaf_block))
                    return false;

                const u16 entries = load16(leaf + 2);
                const u16 maximum = load16(leaf + 4);

                if (entries > maximum || count == 0 || count > extent_max_length)
                    return false;

                if (entries == 0)
                    return true;

                u16 position = 0;

                while (position < entries) {
                    if (load32(node_entry(leaf, position)) > logical)
                        break;

                    ++position;
                }

                if (position == 0)
                    return true;

                u8* previous = node_entry(leaf, static_cast<u16>(position - 1));

                const u16 encoded = load16(previous + 4);
                const u32 length  = extent_length(encoded);

                if (encoded > extent_max_length || length + count > extent_max_length)
                    return true;

                if (static_cast<u64>(load32(previous)) + length != logical)
                    return true;

                if (extent_start(previous) + length != physical)
                    return true;

                store16(previous + 4, static_cast<u16>(length + count));

                if (!leaf_root && !write_node(leaf_block, leaf))
                    return false;

                merged = true;

                return true;
            }

            private:
            bool insert_impl(u32 logical, u64 physical, u32 length = 1) {
                u8* root = _node.block_area();

                u16 entries = 0;
                u16 maximum = 0;
                u16 depth   = load16(root + 6);

                if (!read_header(_g, root, true, depth, entries, maximum))
                    return false;

                bool full = false;

                if (!leaf_full(logical, full))
                    return false;

                if (!full) {
                    u8 scratch[4096];

                    u8* leaf = nullptr;

                    bool leaf_root  = false;
                    u64  leaf_block = 0;

                    if (!read_leaf(_v, _node, _g, logical, scratch, leaf, leaf_root,
                                   leaf_block))
                        return false;

                    if (!insert_extent_entry(leaf, logical, physical, length))
                        return false;

                    if (!leaf_root && !write_node(leaf_block, leaf))
                        return false;

                    return true;
                }

                if (entries >= extent_root_entries && !grow_root())
                    return false;

                split_result result;

                if (!insert_at(root, true, 0, load16(root + 6), 0, logical, physical,
                               length, result))
                    return false;

                return !result.split;
            }

            bool leaf_full(u32 logical, bool& full) {
                u8 scratch[4096];

                u8* leaf = nullptr;

                bool leaf_root  = false;
                u64  leaf_block = 0;

                if (!read_leaf(_v, _node, _g, logical, scratch, leaf, leaf_root,
                               leaf_block))
                    return false;

                full = load16(leaf + 2) >= load16(leaf + 4);

                return true;
            }

            bool grow_root() {
                u8* root = _node.block_area();

                const u16 depth = load16(root + 6);

                if (depth >= extent_max_depth)
                    return false;

                u64 block = 0;

                if (!push_alloc(block))
                    return false;

                u8 copy[4096];

                for (u32 i = 0; i < _g.block_size; ++i) {
                    copy[i] = 0;
                }

                copy_bytes(copy, root, 60);
                store16(copy + 4, _g.node_max);
                store32(copy + 8, 0);

                if (!write_node(block, copy))
                    return false;

                for (u32 i = 12; i < 60; ++i) {
                    root[i] = 0;
                }

                store16(root + 2, 1);
                store16(root + 4, extent_root_entries);
                store16(root + 6, static_cast<u16>(depth + 1));
                store32(root + 8, 0);
                store_index(root + 12, 0, block);

                return true;
            }

            bool insert_at(u8* block, bool root, u64 block_number, u16 depth, u32 minimum,
                           u32 logical, u64 physical, u32 length, split_result& out) {
                u16 entries = 0;
                u16 maximum = 0;

                if (!read_header(_g, block, root, depth, entries, maximum))
                    return false;

                if (depth == 0) {
                    if (entries < maximum) {
                        if (!insert_extent_entry(block, logical, physical, length))
                            return false;

                        if (!root && !write_node(block_number, block))
                            return false;

                        out.split = false;
                        out.first = load32(node_entry(block, 0));

                        return true;
                    }

                    u64 new_block = 0;

                    if (!push_alloc(new_block))
                        return false;

                    u8 right[4096];

                    for (u32 i = 0; i < _g.block_size; ++i) {
                        right[i] = 0;
                    }

                    copy_bytes(right, block, 12);

                    const u16 half        = static_cast<u16>(entries / 2);
                    const u16 right_count = static_cast<u16>(entries - half);

                    store16(right + 2, right_count);
                    store16(right + 4, maximum);
                    store16(right + 6, 0);
                    store32(right + 8, 0);

                    for (u16 i = 0; i < right_count; ++i) {
                        copy_bytes(node_entry(right, i),
                                   node_entry(block, static_cast<u16>(half + i)), 12);
                    }

                    store16(block + 2, half);

                    if (logical < load32(node_entry(right, 0))) {
                        if (!insert_extent_entry(block, logical, physical, length))
                            return false;
                    }
                    else if (!insert_extent_entry(right, logical, physical, length)) {
                        return false;
                    }

                    if (!write_node(new_block, right))
                        return false;

                    if (!root && !write_node(block_number, block))
                        return false;

                    out.split = true;
                    out.block = new_block;
                    out.key   = load32(node_entry(right, 0));
                    out.first = load32(node_entry(block, 0));

                    return true;
                }

                const u8* selected = nullptr;

                u32 previous       = 0;
                u16 selected_index = 0;

                for (u16 i = 0; i < entries; ++i) {
                    const u8* entry = node_entry(block, i);

                    const u32 first = load32(entry);
                    const u64 child = index_child(entry);

                    if (i == 0) {
                        if (first != minimum)
                            return false;
                    }
                    else if (first <= previous) {
                        return false;
                    }

                    if (load16(entry + 10) != 0 || child == 0 ||
                        child >= _v.blocks_count())
                        return false;

                    previous = first;

                    if (first <= logical) {
                        selected       = entry;
                        selected_index = i;
                    }
                }

                if (selected == nullptr)
                    return false;

                const u64 child_block = index_child(selected);
                const u32 child_key   = load32(selected);

                u8 child_buffer[4096];

                if (!_v.read_block(child_block, child_buffer))
                    return false;

                if (!verify_node_checksum(_g, child_buffer, _node.number,
                                          _node.generation()))
                    return false;

                split_result sub;

                if (!insert_at(child_buffer, false, child_block,
                               static_cast<u16>(depth - 1), child_key, logical, physical,
                               length, sub))
                    return false;

                if (!sub.split) {
                    if (sub.first < child_key)
                        store32(node_entry(block, selected_index), sub.first);

                    if (!root && !write_node(block_number, block))
                        return false;

                    out.split = false;
                    out.first = load32(node_entry(block, 0));

                    return true;
                }

                if (entries < maximum) {
                    if (sub.first < child_key)
                        store32(node_entry(block, selected_index), sub.first);

                    if (!insert_index_entry(block, sub.key, sub.block))
                        return false;

                    if (!root && !write_node(block_number, block))
                        return false;

                    out.split = false;
                    out.first = load32(node_entry(block, 0));

                    return true;
                }

                u64 new_block = 0;

                if (!push_alloc(new_block))
                    return false;

                u8 right[4096];

                for (u32 i = 0; i < _g.block_size; ++i) {
                    right[i] = 0;
                }

                copy_bytes(right, block, 12);

                const u16 half        = static_cast<u16>(entries / 2);
                const u16 right_count = static_cast<u16>(entries - half);

                store16(right + 2, right_count);
                store16(right + 4, maximum);
                store16(right + 6, depth);
                store32(right + 8, 0);

                for (u16 i = 0; i < right_count; ++i) {
                    copy_bytes(node_entry(right, i),
                               node_entry(block, static_cast<u16>(half + i)), 12);
                }

                store16(block + 2, half);

                if (sub.first < child_key && selected_index < half)
                    store32(node_entry(block, selected_index), sub.first);

                if (sub.key < load32(node_entry(right, 0))) {
                    if (!insert_index_entry(block, sub.key, sub.block))
                        return false;
                }
                else if (!insert_index_entry(right, sub.key, sub.block)) {
                    return false;
                }

                if (!write_node(new_block, right))
                    return false;

                if (!root && !write_node(block_number, block))
                    return false;

                out.split = true;
                out.block = new_block;
                out.key   = load32(node_entry(right, 0));
                out.first = load32(node_entry(block, 0));

                return true;
            }

            bool push_alloc(u64& block) {
                if (_count >= sizeof _new_blocks / sizeof _new_blocks[0])
                    return false;

                u64 value = 0;

                if (!_alloc.alloc_block(value))
                    return false;

                _new_blocks[_count++] = value;
                block                 = value;

                return true;
            }

            bool write_node(u64 block_number, u8* block) {
                store_node_checksum(_g, block, _inode, _generation);

                return _v.write_block(block_number, block);
            }

            volume&       _v;
            inode_record& _node;
            space&        _alloc;
            geometry      _g;
            u32           _inode;
            u32           _generation;
            u64           _new_blocks[8]{};
            u32           _count = 0;
        };

        class editor_async {
            public:
            editor_async(volume& v, inode_record& node, space& alloc)
                : _v(v), _node(node), _alloc(alloc), _g(make_geometry(v)),
                  _inode(node.number), _generation(node.generation()) {}

            u32 new_count() const {
                return _count;
            }

            core::task<bool> insert(u32 logical, u64 physical) {
                u8* root = _node.block_area();

                u8 backup[60];

                copy_bytes(backup, root, sizeof backup);

                _count = 0;

                if (task_ok(co_await insert_impl(logical, physical)))
                    co_return true;

                for (u32 i = _count; i != 0; --i) {
                    (void) co_await _alloc.free_block_async(_new_blocks[i - 1], {});
                }

                _count = 0;

                copy_bytes(root, backup, sizeof backup);

                co_return false;
            }

            core::task<bool> try_merge(u32 logical, u64 physical, bool& merged) {
                merged = false;

                u8 scratch[4096];

                u8* leaf = nullptr;

                bool leaf_root  = false;
                u64  leaf_block = 0;

                if (!task_ok(co_await read_leaf_async(_v, _node, _g, logical, scratch,
                                                      leaf, leaf_root, leaf_block, {})))
                    co_return false;

                const u16 entries = load16(leaf + 2);
                const u16 maximum = load16(leaf + 4);

                if (entries > maximum)
                    co_return false;

                if (entries == 0)
                    co_return true;

                u16 position = 0;

                while (position < entries) {
                    if (load32(node_entry(leaf, position)) > logical)
                        break;

                    ++position;
                }

                if (position == 0)
                    co_return true;

                u8* previous = node_entry(leaf, static_cast<u16>(position - 1));

                const u16 encoded = load16(previous + 4);
                const u32 length  = extent_length(encoded);

                if (encoded > extent_max_length || length >= extent_max_length)
                    co_return true;

                if (static_cast<u64>(load32(previous)) + length != logical)
                    co_return true;

                if (extent_start(previous) + length != physical)
                    co_return true;

                store16(previous + 4, static_cast<u16>(length + 1));

                if (!leaf_root && !task_ok(co_await write_node(leaf_block, leaf)))
                    co_return false;

                merged = true;

                co_return true;
            }

            private:
            core::task<bool> insert_impl(u32 logical, u64 physical) {
                u8* root = _node.block_area();

                u16 entries = 0;
                u16 maximum = 0;
                u16 depth   = load16(root + 6);

                if (!read_header(_g, root, true, depth, entries, maximum))
                    co_return false;

                bool full = false;

                if (!task_ok(co_await leaf_full(logical, full)))
                    co_return false;

                if (!full) {
                    u8 scratch[4096];

                    u8* leaf = nullptr;

                    bool leaf_root  = false;
                    u64  leaf_block = 0;

                    if (!task_ok(co_await read_leaf_async(_v, _node, _g, logical, scratch,
                                                          leaf, leaf_root, leaf_block,
                                                          {})))
                        co_return false;

                    if (!insert_extent_entry(leaf, logical, physical))
                        co_return false;

                    if (!leaf_root && !task_ok(co_await write_node(leaf_block, leaf)))
                        co_return false;

                    co_return true;
                }

                if (entries >= extent_root_entries && !task_ok(co_await grow_root()))
                    co_return false;

                split_result result;

                if (!task_ok(co_await insert_at(root, true, 0, load16(root + 6), 0,
                                                logical, physical, result)))
                    co_return false;

                co_return !result.split;
            }

            core::task<bool> leaf_full(u32 logical, bool& full) {
                u8 scratch[4096];

                u8* leaf = nullptr;

                bool leaf_root  = false;
                u64  leaf_block = 0;

                if (!task_ok(co_await read_leaf_async(_v, _node, _g, logical, scratch,
                                                      leaf, leaf_root, leaf_block, {})))
                    co_return false;

                full = load16(leaf + 2) >= load16(leaf + 4);

                co_return true;
            }

            core::task<bool> grow_root() {
                u8* root = _node.block_area();

                const u16 depth = load16(root + 6);

                if (depth >= extent_max_depth)
                    co_return false;

                u64 block = 0;

                if (!task_ok(co_await push_alloc(block)))
                    co_return false;

                u8 copy[4096];

                for (u32 i = 0; i < _g.block_size; ++i) {
                    copy[i] = 0;
                }

                copy_bytes(copy, root, 60);
                store16(copy + 4, _g.node_max);
                store32(copy + 8, 0);

                if (!task_ok(co_await write_node(block, copy)))
                    co_return false;

                for (u32 i = 12; i < 60; ++i) {
                    root[i] = 0;
                }

                store16(root + 2, 1);
                store16(root + 4, extent_root_entries);
                store16(root + 6, static_cast<u16>(depth + 1));
                store32(root + 8, 0);
                store_index(root + 12, 0, block);

                co_return true;
            }

            core::task<bool> insert_at(u8* block, bool root, u64 block_number, u16 depth,
                                       u32 minimum, u32 logical, u64 physical,
                                       split_result& out) {
                u16 entries = 0;
                u16 maximum = 0;

                if (!read_header(_g, block, root, depth, entries, maximum))
                    co_return false;

                if (depth == 0) {
                    if (entries < maximum) {
                        if (!insert_extent_entry(block, logical, physical))
                            co_return false;

                        if (!root && !task_ok(co_await write_node(block_number, block)))
                            co_return false;

                        out.split = false;
                        out.first = load32(node_entry(block, 0));

                        co_return true;
                    }

                    u64 new_block = 0;

                    if (!task_ok(co_await push_alloc(new_block)))
                        co_return false;

                    u8 right[4096];

                    for (u32 i = 0; i < _g.block_size; ++i) {
                        right[i] = 0;
                    }

                    copy_bytes(right, block, 12);

                    const u16 half        = static_cast<u16>(entries / 2);
                    const u16 right_count = static_cast<u16>(entries - half);

                    store16(right + 2, right_count);
                    store16(right + 4, maximum);
                    store16(right + 6, 0);
                    store32(right + 8, 0);

                    for (u16 i = 0; i < right_count; ++i) {
                        copy_bytes(node_entry(right, i),
                                   node_entry(block, static_cast<u16>(half + i)), 12);
                    }

                    store16(block + 2, half);

                    if (logical < load32(node_entry(right, 0))) {
                        if (!insert_extent_entry(block, logical, physical))
                            co_return false;
                    }
                    else if (!insert_extent_entry(right, logical, physical)) {
                        co_return false;
                    }

                    if (!task_ok(co_await write_node(new_block, right)))
                        co_return false;

                    if (!root && !task_ok(co_await write_node(block_number, block)))
                        co_return false;

                    out.split = true;
                    out.block = new_block;
                    out.key   = load32(node_entry(right, 0));
                    out.first = load32(node_entry(block, 0));

                    co_return true;
                }

                const u8* selected = nullptr;

                u32 previous       = 0;
                u16 selected_index = 0;

                for (u16 i = 0; i < entries; ++i) {
                    const u8* entry = node_entry(block, i);

                    const u32 first = load32(entry);
                    const u64 child = index_child(entry);

                    if (i == 0) {
                        if (first != minimum)
                            co_return false;
                    }
                    else if (first <= previous) {
                        co_return false;
                    }

                    if (load16(entry + 10) != 0 || child == 0 ||
                        child >= _v.blocks_count())
                        co_return false;

                    previous = first;

                    if (first <= logical) {
                        selected       = entry;
                        selected_index = i;
                    }
                }

                if (selected == nullptr)
                    co_return false;

                const u64 child_block = index_child(selected);
                const u32 child_key   = load32(selected);

                u8 child_buffer[4096];

                if (!task_ok(co_await _v.read_block_async(child_block, child_buffer, {})))
                    co_return false;

                if (!verify_node_checksum(_g, child_buffer, _node.number,
                                          _node.generation()))
                    co_return false;

                split_result sub;

                if (!task_ok(co_await insert_at(child_buffer, false, child_block,
                                                static_cast<u16>(depth - 1), child_key,
                                                logical, physical, sub)))
                    co_return false;

                if (!sub.split) {
                    if (sub.first < child_key)
                        store32(node_entry(block, selected_index), sub.first);

                    if (!root && !task_ok(co_await write_node(block_number, block)))
                        co_return false;

                    out.split = false;
                    out.first = load32(node_entry(block, 0));

                    co_return true;
                }

                if (entries < maximum) {
                    if (sub.first < child_key)
                        store32(node_entry(block, selected_index), sub.first);

                    if (!insert_index_entry(block, sub.key, sub.block))
                        co_return false;

                    if (!root && !task_ok(co_await write_node(block_number, block)))
                        co_return false;

                    out.split = false;
                    out.first = load32(node_entry(block, 0));

                    co_return true;
                }

                u64 new_block = 0;

                if (!task_ok(co_await push_alloc(new_block)))
                    co_return false;

                u8 right[4096];

                for (u32 i = 0; i < _g.block_size; ++i) {
                    right[i] = 0;
                }

                copy_bytes(right, block, 12);

                const u16 half        = static_cast<u16>(entries / 2);
                const u16 right_count = static_cast<u16>(entries - half);

                store16(right + 2, right_count);
                store16(right + 4, maximum);
                store16(right + 6, depth);
                store32(right + 8, 0);

                for (u16 i = 0; i < right_count; ++i) {
                    copy_bytes(node_entry(right, i),
                               node_entry(block, static_cast<u16>(half + i)), 12);
                }

                store16(block + 2, half);

                if (sub.first < child_key && selected_index < half)
                    store32(node_entry(block, selected_index), sub.first);

                if (sub.key < load32(node_entry(right, 0))) {
                    if (!insert_index_entry(block, sub.key, sub.block))
                        co_return false;
                }
                else if (!insert_index_entry(right, sub.key, sub.block)) {
                    co_return false;
                }

                if (!task_ok(co_await write_node(new_block, right)))
                    co_return false;

                if (!root && !task_ok(co_await write_node(block_number, block)))
                    co_return false;

                out.split = true;
                out.block = new_block;
                out.key   = load32(node_entry(right, 0));
                out.first = load32(node_entry(block, 0));

                co_return true;
            }

            core::task<bool> push_alloc(u64& block) {
                if (_count >= sizeof _new_blocks / sizeof _new_blocks[0])
                    co_return false;

                u64 value = 0;

                if (!task_ok(co_await _alloc.alloc_block_async(value, {})))
                    co_return false;

                _new_blocks[_count++] = value;
                block                 = value;

                co_return true;
            }

            core::task<bool> write_node(u64 block_number, u8* block) {
                store_node_checksum(_g, block, _inode, _generation);

                co_return task_ok(co_await _v.write_block_async(block_number, block, {}));
            }

            volume&       _v;
            inode_record& _node;
            space&        _alloc;
            geometry      _g;
            u32           _inode;
            u32           _generation;
            u64           _new_blocks[8]{};
            u32           _count = 0;
        };

        core::task<bool> free_range_async(const volume& v, space& alloc, u64 start,
                                          u32 from, u32 length, u32& freed,
                                          core::cltoken token) {
            if (from >= length)
                co_return true;

            const u32 unit  = v.allocation_unit();
            const u64 begin = start + from;
            const u64 end   = start + length;

            if (unit == 1) {
                for (u64 block = begin; block < end; ++block) {
                    if (!task_ok(co_await alloc.free_block_async(block, token)))
                        co_return false;

                    ++freed;
                }

                co_return true;
            }

            u64 cluster = unit_first(v, begin);

            if (from != 0 && begin != cluster)
                cluster += unit;

            for (; cluster < end; cluster += unit) {
                bool released = false;

                if (!task_ok(
                        co_await alloc.release_block_async(cluster, released, token)))
                    co_return false;

                if (released)
                    ++freed;
            }

            co_return true;
        }

        core::task<bool> release_extent_async(const volume& v, space& alloc,
                                              const u8* entry, u32 from, u32& freed,
                                              core::cltoken token) {
            const u16 encoded = load16(entry + 4);
            const u32 length  = extent_length(encoded);
            const u64 start   = extent_start(entry);

            if (start == 0 || from >= length)
                co_return true;

            auto result =
                co_await free_range_async(v, alloc, start, from, length, freed, token);

            co_return task_ok(result);
        }

        core::task<bool> prune_leaf_async(volume& v, space& alloc, u8* block, u32 keep,
                                          u32& freed, bool& changed,
                                          core::cltoken token) {
            u16 entries = load16(block + 2);

            changed = false;

            u16 position = 0;

            while (position < entries) {
                u8* entry = node_entry(block, position);

                const u32 first   = load32(entry);
                const u16 encoded = load16(entry + 4);
                const u32 length  = extent_length(encoded);

                if (first >= keep) {
                    if (!task_ok(co_await release_extent_async(v, alloc, entry, 0, freed,
                                                               token)))
                        co_return false;

                    for (u16 i = position; i + 1 < entries; ++i) {
                        copy_bytes(node_entry(block, i),
                                   node_entry(block, static_cast<u16>(i + 1)), 12);
                    }

                    --entries;
                    store16(block + 2, entries);

                    changed = true;

                    continue;
                }

                if (static_cast<u64>(first) + length > keep) {
                    const u32 keep_length = keep - first;

                    if (!task_ok(co_await release_extent_async(
                            v, alloc, entry, keep_length, freed, token)))
                        co_return false;

                    store16(entry + 4, static_cast<u16>(keep_length));

                    changed = true;
                }

                ++position;
            }

            co_return true;
        }

        core::task<bool> prune_node_async(volume& v, space& alloc, const geometry& g,
                                          inode_record& node, u8* block, bool root,
                                          u64 block_number, u16 depth, u32 keep,
                                          u32& freed, core::cltoken token) {
            u16 entries = 0;
            u16 maximum = 0;

            if (!read_header(g, block, root, depth, entries, maximum))
                co_return false;

            if (depth == 0) {
                bool changed = false;

                if (!task_ok(co_await prune_leaf_async(v, alloc, block, keep, freed,
                                                       changed, token)))
                    co_return false;

                if (changed && !root) {
                    store_node_checksum(g, block, node.number, node.generation());

                    if (!task_ok(
                            co_await v.write_block_async(block_number, block, token)))
                        co_return false;
                }

                co_return true;
            }

            bool changed  = false;
            u16  position = 0;

            while (position < entries) {
                u8* entry = node_entry(block, position);

                const u64 child = index_child(entry);

                if (child == 0 || child >= v.blocks_count())
                    co_return false;

                u8 child_block[4096];

                if (!task_ok(co_await v.read_block_async(child, child_block, token)))
                    co_return false;

                if (!verify_node_checksum(g, child_block, node.number, node.generation()))
                    co_return false;

                if (!task_ok(co_await prune_node_async(
                        v, alloc, g, node, child_block, false, child,
                        static_cast<u16>(depth - 1), keep, freed, token)))
                    co_return false;

                if (load16(child_block + 2) == 0) {
                    if (!task_ok(co_await alloc.free_block_async(child, token)))
                        co_return false;

                    ++freed;

                    for (u16 i = position; i + 1 < entries; ++i) {
                        copy_bytes(node_entry(block, i),
                                   node_entry(block, static_cast<u16>(i + 1)), 12);
                    }

                    --entries;
                    store16(block + 2, entries);

                    changed = true;

                    continue;
                }

                const u32 child_key = load32(node_entry(child_block, 0));

                if (child_key != load32(entry)) {
                    store32(entry, child_key);

                    changed = true;
                }

                ++position;
            }

            if (root) {
                if (entries == 0) {
                    for (u32 i = 0; i < 60; ++i) {
                        block[i] = 0;
                    }

                    store16(block, extent_magic);
                    store16(block + 2, 0);
                    store16(block + 4, extent_root_entries);
                    store16(block + 6, 0);
                    store32(block + 8, 0);
                }

                co_return true;
            }

            if (changed) {
                store_node_checksum(g, block, node.number, node.generation());

                if (!task_ok(co_await v.write_block_async(block_number, block, token)))
                    co_return false;
            }

            co_return true;
        }

        // Release the allocation units covered by `[start + from, start + length)`
        // and count them in `freed`.  A bigalloc unit is freed once even when
        // two extents share its blocks; the trailing partial unit that still
        // holds a kept block stays allocated.
        bool free_range(const volume& v, space& alloc, u64 start, u32 from, u32 length,
                        u32& freed) {
            if (from >= length)
                return true;

            const u32 unit  = v.allocation_unit();
            const u64 begin = start + from;
            const u64 end   = start + length;

            if (unit == 1) {
                for (u64 block = begin; block < end; ++block) {
                    if (!alloc.free_block(block))
                        return false;

                    ++freed;
                }

                return true;
            }

            u64 cluster = unit_first(v, begin);

            if (from != 0 && begin != cluster)
                cluster += unit;

            for (; cluster < end; cluster += unit) {
                bool released = false;

                if (!alloc.release_block(cluster, released))
                    return false;

                if (released)
                    ++freed;
            }

            return true;
        }

        bool release_extent(const volume& v, space& alloc, const u8* entry, u32 from,
                            u32& freed) {
            const u16 encoded = load16(entry + 4);
            const u32 length  = extent_length(encoded);
            const u64 start   = extent_start(entry);

            // Unwritten (preallocated) extents own their physical blocks too;
            // only their read semantics differ, so free them like any other.
            if (start == 0 || from >= length)
                return true;

            return free_range(v, alloc, start, from, length, freed);
        }

        bool prune_leaf(const volume& v, space& alloc, u8* block, u32 keep, u32& freed,
                        bool& changed) {
            u16 entries = load16(block + 2);

            changed = false;

            u16 position = 0;

            while (position < entries) {
                u8* entry = node_entry(block, position);

                const u32 first   = load32(entry);
                const u16 encoded = load16(entry + 4);
                const u32 length  = extent_length(encoded);

                if (first >= keep) {
                    if (!release_extent(v, alloc, entry, 0, freed))
                        return false;

                    for (u16 i = position; i + 1 < entries; ++i) {
                        copy_bytes(node_entry(block, i),
                                   node_entry(block, static_cast<u16>(i + 1)), 12);
                    }

                    --entries;
                    store16(block + 2, entries);

                    changed = true;

                    continue;
                }

                if (static_cast<u64>(first) + length > keep) {
                    const u32 keep_length = keep - first;

                    if (!release_extent(v, alloc, entry, keep_length, freed))
                        return false;

                    store16(entry + 4, static_cast<u16>(keep_length));

                    changed = true;
                }

                ++position;
            }

            return true;
        }

        bool prune_node(volume& v, space& alloc, const geometry& g, inode_record& node,
                        u8* block, bool root, u64 block_number, u16 depth, u32 keep,
                        u32& freed) {
            u16 entries = 0;
            u16 maximum = 0;

            if (!read_header(g, block, root, depth, entries, maximum))
                return false;

            if (depth == 0) {
                bool changed = false;

                if (!prune_leaf(v, alloc, block, keep, freed, changed))
                    return false;

                if (changed && !root) {
                    store_node_checksum(g, block, node.number, node.generation());

                    if (!v.write_block(block_number, block))
                        return false;
                }

                return true;
            }

            bool changed  = false;
            u16  position = 0;

            while (position < entries) {
                u8* entry = node_entry(block, position);

                const u64 child = index_child(entry);

                if (child == 0 || child >= v.blocks_count())
                    return false;

                u8 child_block[4096];

                if (!v.read_block(child, child_block))
                    return false;

                if (!verify_node_checksum(g, child_block, node.number, node.generation()))
                    return false;

                if (!prune_node(v, alloc, g, node, child_block, false, child,
                                static_cast<u16>(depth - 1), keep, freed))
                    return false;

                if (load16(child_block + 2) == 0) {
                    if (!alloc.free_block(child))
                        return false;

                    ++freed;

                    for (u16 i = position; i + 1 < entries; ++i) {
                        copy_bytes(node_entry(block, i),
                                   node_entry(block, static_cast<u16>(i + 1)), 12);
                    }

                    --entries;
                    store16(block + 2, entries);

                    changed = true;

                    continue;
                }

                const u32 child_key = load32(node_entry(child_block, 0));

                if (child_key != load32(entry)) {
                    store32(entry, child_key);

                    changed = true;
                }

                ++position;
            }

            if (root) {
                if (entries == 0) {
                    for (u32 i = 0; i < 60; ++i) {
                        block[i] = 0;
                    }

                    store16(block, extent_magic);
                    store16(block + 2, 0);
                    store16(block + 4, extent_root_entries);
                    store16(block + 6, 0);
                    store32(block + 8, 0);
                }

                return true;
            }

            if (changed) {
                store_node_checksum(g, block, node.number, node.generation());

                if (!v.write_block(block_number, block))
                    return false;
            }

            return true;
        }
    } // namespace

    bool extent::map(volume& v, const inode_record& node, u32 logical, u64& physical) {
        if ((node.flags() & inode_inline_data) != 0)
            return false;

        if ((node.flags() & inode_extents) == 0)
            return indirect::map(v, node, logical, physical);

        const geometry g    = make_geometry(v);
        const u8*      root = node.block_area();

        const u16 depth = load16(root + 6);

        bool found = false;

        physical = 0;

        return locate_node(v, g, node, root, true, depth, 0, logical, physical, found);
    }

    u64 extent::next_physical(const inode_record& node) {
        if ((node.flags() & inode_inline_data) != 0 ||
            (node.flags() & inode_extents) == 0)
            return 0;

        const u8* root = node.block_area();

        const u16 depth = load16(root + 6);

        if (load16(root) != extent_magic || depth != 0)
            return 0;

        const u16 entries = load16(root + 2);
        const u16 maximum = load16(root + 4);

        if (entries == 0 || entries > maximum || maximum > extent_root_entries)
            return 0;

        const u8* last = node_entry(root, static_cast<u16>(entries - 1));

        return extent_start(last) + extent_length(load16(last + 4));
    }

    core::task<bool> extent::map_async(volume& v, const inode_record& node, u32 logical,
                                       u64& physical, core::cltoken token) {
        if ((node.flags() & inode_inline_data) != 0)
            co_return false;

        if ((node.flags() & inode_extents) == 0) {
            auto result = co_await indirect::map_async(v, node, logical, physical, token);

            co_return task_ok(result);
        }

        const geometry g    = make_geometry(v);
        const u8*      root = node.block_area();

        const u16 depth = load16(root + 6);

        bool found = false;

        physical = 0;

        auto result = co_await locate_node_async(v, g, node, root, true, depth, 0,
                                                 logical, physical, found, token);

        co_return task_ok(result);
    }

    bool extent::map_or_alloc(volume& v, space& alloc, inode_record& node, u32 logical,
                              u64& physical) {
        if (!v.writable())
            return false;

        if ((node.flags() & inode_inline_data) != 0)
            return false;

        if ((node.flags() & inode_extents) == 0) {
            // Indirect pointers cannot describe cluster ownership; a
            // bigalloc inode always carries the extents flag.
            if (v.has_bigalloc())
                return false;

            return indirect::map_or_alloc(v, alloc, node, logical, physical);
        }

        const geometry g    = make_geometry(v);
        const u8*      root = node.block_area();

        const u16 depth = load16(root + 6);

        bool found    = false;
        u64  existing = 0;

        if (!locate_node(v, g, node, root, true, depth, 0, logical, existing, found))
            return false;

        if (found) {
            if (existing == 0)
                return false;

            physical = existing;

            return true;
        }

        const u64 unit    = unit_sectors(v);
        u64       charge  = unit;
        u64       block   = 0;
        u64       release = 0;

        if (v.has_bigalloc()) {
            // A cluster already owned by the previous logical block covers
            // this one: reuse it instead of allocating a second cluster.
            charge = 0;

            if (logical != 0) {
                u64  previous       = 0;
                bool previous_found = false;

                if (!locate_node(v, g, node, root, true, depth, 0, logical - 1, previous,
                                 previous_found))
                    return false;

                if (previous_found && previous != 0 && previous + 1 < v.blocks_count() &&
                    same_unit(v, previous, previous + 1))
                    block = previous + 1;
            }

            if (block == 0) {
                u64 cluster = 0;

                if (!alloc.alloc_block(cluster))
                    return false;

                block   = cluster + (logical % v.allocation_unit());
                charge  = unit;
                release = cluster;
            }
        }
        else {
            if (!alloc.alloc_block(block))
                return false;

            release = block;
        }

        editor edit(v, node, alloc);

        bool merged = false;

        if (!edit.try_merge(logical, block, merged)) {
            if (release != 0)
                (void) alloc.free_block(release);

            return false;
        }

        if (!merged && !edit.insert(logical, block)) {
            if (release != 0)
                (void) alloc.free_block(release);

            return false;
        }

        node.set_blocks(node.blocks() + charge + unit * edit.new_count());

        physical = block;

        return true;
    }

    bool extent::map_or_alloc_run(volume& v, space& alloc, inode_record& node,
                                  u32 logical, u32 count, u64& physical) {
        if (count == 0 || count > extent_max_length || !v.writable() ||
            v.allocation_unit() != 1 || !v.has_extents_feature() ||
            (node.flags() & inode_inline_data) != 0 ||
            (node.flags() & inode_extents) == 0)
            return false;

        const geometry g    = make_geometry(v);
        const u8*      root = node.block_area();

        const u16 depth = load16(root + 6);

        bool free = true;

        if (!range_is_free(v, g, node, root, true, depth, 0, logical, count, free) ||
            !free)
            return false;

        u64 start = 0;

        if (!alloc.alloc_block_run(start, count))
            return false;

        editor edit(v, node, alloc);

        bool merged = false;

        if (!edit.try_merge(logical, start, merged, count) ||
            (!merged && !edit.insert_range(logical, start, count))) {
            for (u32 i = 0; i < count; ++i) {
                (void) alloc.free_block(start + i);
            }

            return false;
        }

        node.set_blocks(node.blocks() + unit_sectors(v) * count +
                        unit_sectors(v) * edit.new_count());

        physical = start;

        return true;
    }

    core::task<bool> extent::map_or_alloc_async(volume& v, space& alloc,
                                                inode_record& node, u32 logical,
                                                u64& physical, core::cltoken token) {
        if (!v.writable())
            co_return false;

        if ((node.flags() & inode_inline_data) != 0)
            co_return false;

        if ((node.flags() & inode_extents) == 0) {
            if (v.has_bigalloc())
                co_return false;

            // Legacy indirect inodes are rare; the allocator path is
            // synchronous and keeps its service pump for them.
            co_return indirect::map_or_alloc(v, alloc, node, logical, physical);
        }

        const geometry g    = make_geometry(v);
        const u8*      root = node.block_area();

        const u16 depth = load16(root + 6);

        bool found    = false;
        u64  existing = 0;

        if (!task_ok(co_await locate_node_async(v, g, node, root, true, depth, 0, logical,
                                                existing, found, token)))
            co_return false;

        if (found) {
            if (existing == 0)
                co_return false;

            physical = existing;

            co_return true;
        }

        const u64 unit    = unit_sectors(v);
        u64       charge  = unit;
        u64       block   = 0;
        u64       release = 0;

        if (v.has_bigalloc()) {
            charge = 0;

            if (logical != 0) {
                u64  previous       = 0;
                bool previous_found = false;

                if (!task_ok(co_await locate_node_async(v, g, node, root, true, depth, 0,
                                                        logical - 1, previous,
                                                        previous_found, token)))
                    co_return false;

                if (previous_found && previous != 0 && previous + 1 < v.blocks_count() &&
                    same_unit(v, previous, previous + 1))
                    block = previous + 1;
            }

            if (block == 0) {
                u64 cluster = 0;

                if (!task_ok(co_await alloc.alloc_block_async(cluster, token)))
                    co_return false;

                block   = cluster + (logical % v.allocation_unit());
                charge  = unit;
                release = cluster;
            }
        }
        else {
            if (!task_ok(co_await alloc.alloc_block_async(block, token)))
                co_return false;

            release = block;
        }

        editor_async edit(v, node, alloc);

        bool merged = false;

        if (!task_ok(co_await edit.try_merge(logical, block, merged))) {
            if (release != 0)
                (void) co_await alloc.free_block_async(release, token);

            co_return false;
        }

        if (!merged && !task_ok(co_await edit.insert(logical, block))) {
            if (release != 0)
                (void) co_await alloc.free_block_async(release, token);

            co_return false;
        }

        node.set_blocks(node.blocks() + charge + unit * edit.new_count());

        physical = block;

        co_return true;
    }

    bool extent::truncate(volume& v, space& alloc, inode_record& node, u64 new_size) {
        if (!v.writable())
            return false;

        if ((node.flags() & inode_inline_data) != 0)
            return false;

        if ((node.flags() & inode_extents) == 0) {
            if (v.has_bigalloc())
                return false;

            return indirect::truncate(v, alloc, node, new_size);
        }

        const u64 block_size = v.block_size();
        if (block_size == 0)
            return false;

        if (new_size >= node.size()) {
            node.set_size(new_size);

            return true;
        }

        const u64 keep_wide =
            new_size / block_size + (new_size % block_size != 0 ? 1 : 0);

        if (keep_wide > ~u32{0})
            return false;

        const geometry g    = make_geometry(v);
        u8*            root = node.block_area();

        const u16 depth = load16(root + 6);

        if (load16(root) != extent_magic || depth > extent_max_depth)
            return false;

        u32 freed = 0;

        if (!prune_node(v, alloc, g, node, root, true, 0, depth,
                        static_cast<u32>(keep_wide), freed))
            return false;

        const u64 reclaimed = static_cast<u64>(freed) * unit_sectors(v);

        node.set_blocks(node.blocks() > reclaimed ? node.blocks() - reclaimed : 0);
        node.set_size(new_size);

        if (new_size == 0)
            node.set_blocks(0);

        return true;
    }

    bool extent::free_all(volume& v, space& alloc, inode_record& node) {
        // Inline inodes keep their payload in i_block and the inode body, so
        // there are no data or pointer blocks to free.
        if ((node.flags() & inode_inline_data) != 0)
            return true;

        if ((node.flags() & inode_extents) == 0) {
            if (v.has_bigalloc())
                return false;

            return indirect::free_all(v, alloc, node);
        }

        return truncate(v, alloc, node, 0);
    }

    core::task<bool> extent::truncate_async(volume& v, space& alloc, inode_record& node,
                                            u64 new_size, core::cltoken token) {
        if (!v.writable())
            co_return false;

        if ((node.flags() & inode_inline_data) != 0)
            co_return false;

        if ((node.flags() & inode_extents) == 0) {
            if (v.has_bigalloc())
                co_return false;

            co_return indirect::truncate(v, alloc, node, new_size);
        }

        const u64 block_size = v.block_size();
        if (block_size == 0)
            co_return false;

        if (new_size >= node.size()) {
            node.set_size(new_size);

            co_return true;
        }

        const u64 keep_wide =
            new_size / block_size + (new_size % block_size != 0 ? 1 : 0);

        if (keep_wide > ~u32{0})
            co_return false;

        const geometry g    = make_geometry(v);
        u8*            root = node.block_area();

        const u16 depth = load16(root + 6);

        if (load16(root) != extent_magic || depth > extent_max_depth)
            co_return false;

        u32 freed = 0;

        if (!task_ok(co_await prune_node_async(v, alloc, g, node, root, true, 0, depth,
                                               static_cast<u32>(keep_wide), freed,
                                               token)))
            co_return false;

        const u64 reclaimed = static_cast<u64>(freed) * unit_sectors(v);

        node.set_blocks(node.blocks() > reclaimed ? node.blocks() - reclaimed : 0);
        node.set_size(new_size);

        if (new_size == 0)
            node.set_blocks(0);

        co_return true;
    }

    core::task<bool> extent::free_all_async(volume& v, space& alloc, inode_record& node,
                                            core::cltoken token) {
        if ((node.flags() & inode_inline_data) != 0)
            co_return true;

        if ((node.flags() & inode_extents) == 0) {
            if (v.has_bigalloc())
                co_return false;

            co_return indirect::free_all(v, alloc, node);
        }

        auto result = co_await truncate_async(v, alloc, node, 0, token);

        co_return task_ok(result);
    }

    u64 extent::max_blocks(const volume& v, const inode_record& node) {
        if ((node.flags() & (inode_inline_data | inode_extents)) == 0)
            return indirect::max_blocks(v);

        const geometry g = make_geometry(v);

        const u64 bound = u64{1} << 32;

        if (g.node_max == 0)
            return 0;

        u64 extents = extent_root_entries;

        for (u16 depth = 0; depth < extent_max_depth; ++depth) {
            if (extents > bound / g.node_max)
                return bound;

            extents *= g.node_max;
        }

        if (extents > bound / extent_max_length)
            return bound;

        extents *= extent_max_length;

        return extents > bound ? bound : extents;
    }
} // namespace astia::ext4
