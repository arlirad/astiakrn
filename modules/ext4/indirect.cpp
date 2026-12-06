#include "indirect.hpp"

#include "task_result.hpp"

namespace astia::ext4 {
    namespace {
        constexpr u32 direct_blocks = 12;
        constexpr u32 max_levels    = 3;
        constexpr u64 pointer_limit = 0xFFFFFFFFu;

        bool representable(u64 block) {
            return block <= pointer_limit;
        }

        bool map_node(volume& v, u64 block, u32 level, u32 logical, u64& physical) {
            if (block == 0) {
                physical = 0;

                return true;
            }

            if (!representable(block))
                return false;

            const u64 blocks = v.blocks_count();

            if (level == 0 || block >= blocks)
                return false;

            const u32 pointers = v.block_size() / 4;
            if (pointers == 0)
                return false;

            u8 data[sector_size_max]{};

            if (!v.read_block(block, data))
                return false;

            u64 span = 1;

            for (u32 i = 1; i < level; ++i) {
                if (span > ~u64{0} / pointers)
                    return false;

                span *= pointers;
            }

            const u64 index = logical / span;
            if (index >= pointers)
                return false;

            const u64 child = load32(data + index * 4);

            if (level == 1) {
                if (child >= blocks)
                    return false;

                physical = child;

                return true;
            }

            if (!representable(child))
                return false;

            return map_node(v, child, level - 1, static_cast<u32>(logical % span),
                            physical);
        }

        core::task<bool> map_node_async(volume& v, u64 block, u32 level, u32 logical,
                                        u64& physical, core::cltoken token) {
            if (block == 0) {
                physical = 0;

                co_return true;
            }

            if (!representable(block))
                co_return false;

            const u64 blocks = v.blocks_count();

            if (level == 0 || block >= blocks)
                co_return false;

            const u32 pointers = v.block_size() / 4;
            if (pointers == 0)
                co_return false;

            u8 data[sector_size_max]{};

            if (!task_ok(co_await v.read_block_async(block, data, token)))
                co_return false;

            u64 span = 1;

            for (u32 i = 1; i < level; ++i) {
                if (span > ~u64{0} / pointers)
                    co_return false;

                span *= pointers;
            }

            const u64 index = logical / span;
            if (index >= pointers)
                co_return false;

            const u64 child = load32(data + index * 4);

            if (level == 1) {
                if (child >= blocks)
                    co_return false;

                physical = child;

                co_return true;
            }

            if (!representable(child))
                co_return false;

            auto result = co_await map_node_async(
                v, child, level - 1, static_cast<u32>(logical % span), physical, token);

            co_return task_ok(result);
        }

        bool free_tree(volume& v, space& alloc, u64 block, u32 level, u64& freed,
                       u64 sectors_per_block) {
            if (level == 0 || !representable(block) || block >= v.blocks_count())
                return false;

            const u32 pointers = v.block_size() / 4;
            if (pointers == 0)
                return false;

            u8 data[sector_size_max]{};

            if (!v.read_block(block, data))
                return false;

            for (u32 index = 0; index < pointers; ++index) {
                const u64 child = load32(data + index * 4);
                if (child == 0)
                    continue;

                if (!representable(child))
                    return false;

                if (level == 1) {
                    if (!alloc.free_block(child))
                        return false;

                    freed += sectors_per_block;
                }
                else if (!free_tree(v, alloc, child, level - 1, freed,
                                    sectors_per_block)) {
                    return false;
                }
            }

            if (!alloc.free_block(block))
                return false;

            freed += sectors_per_block;

            return true;
        }

        bool prune_node(volume& v, space& alloc, u64 block, u32 level, u64 base, u64 keep,
                        u64& freed, u64 sectors_per_block, bool& empty) {
            empty = false;

            if (level == 0 || !representable(block) || block >= v.blocks_count())
                return false;

            const u32 pointers = v.block_size() / 4;
            if (pointers == 0)
                return false;

            u64 span = 1;

            for (u32 i = 1; i < level; ++i) {
                if (span > ~u64{0} / pointers)
                    return false;

                span *= pointers;
            }

            u8 data[sector_size_max]{};
            u8 original[sector_size_max]{};

            if (!v.read_block(block, data))
                return false;

            for (u32 i = 0; i < v.block_size(); ++i) {
                original[i] = data[i];
            }

            bool retained = false;
            bool changed  = false;

            for (u32 index = 0; index < pointers; ++index) {
                u8* entry = data + index * 4;

                const u64 child = load32(entry);

                if (child == 0)
                    continue;

                if (!representable(child) || child >= v.blocks_count())
                    return false;

                const u64 child_base = base + index * span;
                if (child_base >= keep) {
                    store32(entry, 0);

                    changed = true;

                    continue;
                }

                if (level == 1) {
                    retained = true;

                    continue;
                }

                bool child_empty = false;

                if (!prune_node(v, alloc, child, level - 1, child_base, keep, freed,
                                sectors_per_block, child_empty))
                    return false;

                if (child_empty) {
                    store32(entry, 0);

                    changed = true;
                }
                else {
                    retained = true;
                }
            }

            if (changed) {
                if (!v.write_block(block, data)) {
                    v.mark_failed();

                    return false;
                }

                for (u32 index = 0; index < pointers; ++index) {
                    const u64 child = load32(original + index * 4);

                    if (child == 0 || load32(data + index * 4) != 0)
                        continue;

                    if (level == 1) {
                        if (!alloc.free_block(child)) {
                            v.mark_failed();

                            return false;
                        }

                        freed += sectors_per_block;
                    }
                    else if (!free_tree(v, alloc, child, level - 1, freed,
                                        sectors_per_block)) {
                        v.mark_failed();

                        return false;
                    }
                }
            }

            if (!retained)
                empty = true;

            return true;
        }
    } // namespace

    core::task<bool> indirect::map_async(volume& v, const inode_record& node, u32 logical,
                                         u64& physical, core::cltoken token) {
        const u8* area = node.block_area();

        const u64 blocks = v.blocks_count();

        if (logical < direct_blocks) {
            const u64 direct = load32(area + logical * 4);
            if (direct >= blocks)
                co_return false;

            physical = direct;

            co_return true;
        }

        const u32 pointers = v.block_size() / 4;
        if (pointers == 0)
            co_return false;

        u64       remaining   = logical - direct_blocks;
        const u64 single_span = pointers;

        if (remaining < single_span) {
            auto result =
                co_await map_node_async(v, load32(area + direct_blocks * 4), 1,
                                        static_cast<u32>(remaining), physical, token);

            co_return task_ok(result);
        }

        remaining -= single_span;

        const u64 double_span = single_span * pointers;

        if (remaining < double_span) {
            auto result =
                co_await map_node_async(v, load32(area + (direct_blocks + 1) * 4), 2,
                                        static_cast<u32>(remaining), physical, token);

            co_return task_ok(result);
        }

        remaining -= double_span;

        const u64 triple_span = double_span * pointers;

        if (remaining < triple_span) {
            auto result =
                co_await map_node_async(v, load32(area + (direct_blocks + 2) * 4), 3,
                                        static_cast<u32>(remaining), physical, token);

            co_return task_ok(result);
        }

        co_return false;
    }

    bool indirect::map(volume& v, const inode_record& node, u32 logical, u64& physical) {
        const u8* area = node.block_area();

        const u64 blocks = v.blocks_count();

        if (logical < direct_blocks) {
            const u64 direct = load32(area + logical * 4);
            if (direct >= blocks)
                return false;

            physical = direct;

            return true;
        }

        const u32 pointers = v.block_size() / 4;
        if (pointers == 0)
            return false;

        u64       remaining   = logical - direct_blocks;
        const u64 single_span = pointers;

        if (remaining < single_span)
            return map_node(v, load32(area + direct_blocks * 4), 1,
                            static_cast<u32>(remaining), physical);

        remaining -= single_span;

        const u64 double_span = single_span * pointers;

        if (remaining < double_span)
            return map_node(v, load32(area + (direct_blocks + 1) * 4), 2,
                            static_cast<u32>(remaining), physical);

        remaining -= double_span;

        const u64 triple_span = double_span * pointers;

        if (remaining < triple_span)
            return map_node(v, load32(area + (direct_blocks + 2) * 4), 3,
                            static_cast<u32>(remaining), physical);

        return false;
    }

    bool indirect::map_or_alloc(volume& v, space& alloc, inode_record& node, u32 logical,
                                u64& physical) {
        if (!v.writable())
            return false;

        const u32 block_size = v.block_size();

        if (block_size == 0 || block_size > sector_size_max || block_size % 4 != 0)
            return false;

        const u32 pointers = block_size / 4;
        if (pointers == 0)
            return false;

        const u64 blocks  = v.blocks_count();
        const u64 sectors = block_size / 512;

        u8* area = node.block_area();

        if (logical < direct_blocks) {
            const u64 direct = load32(area + logical * 4);
            if (direct != 0) {
                if (direct >= blocks)
                    return false;

                physical = direct;

                return true;
            }

            u64 allocated = 0;

            if (!alloc.alloc_block(allocated) || !representable(allocated)) {
                if (allocated != 0)
                    (void) alloc.free_block(allocated);

                return false;
            }

            store32(area + logical * 4, static_cast<u32>(allocated));
            node.set_blocks(node.blocks() + sectors);

            physical = allocated;

            return true;
        }

        u64 remaining = logical - direct_blocks;
        u32 level     = 0;

        if (remaining < pointers) {
            level = 1;
        }
        else {
            remaining -= pointers;

            if (remaining < static_cast<u64>(pointers) * pointers) {
                level = 2;
            }
            else {
                remaining -= static_cast<u64>(pointers) * pointers;

                if (remaining < static_cast<u64>(pointers) * pointers * pointers)
                    level = 3;
                else
                    return false;
            }
        }

        u8   data[max_levels][sector_size_max]{};
        u64  numbers[max_levels]{};
        u32  indices[max_levels]{};
        bool fresh[max_levels]{};
        bool dirty[max_levels]{};

        u64 span = 1;

        for (u32 i = 1; i < level; ++i) {
            if (span > ~u64{0} / pointers)
                return false;

            span *= pointers;
        }

        u64  offset     = remaining;
        u64  current    = load32(area + (direct_blocks + level - 1) * 4);
        u64  data_block = 0;
        bool ok         = true;

        for (u32 depth = 0; depth < level; ++depth) {
            const u32 index = static_cast<u32>((offset / span) % pointers);

            indices[depth] = index;

            if (current == 0) {
                u64 allocated = 0;

                if (!alloc.alloc_block(allocated) || !representable(allocated)) {
                    if (allocated != 0)
                        (void) alloc.free_block(allocated);

                    ok = false;

                    break;
                }

                numbers[depth] = allocated;
                fresh[depth]   = true;
                dirty[depth]   = true;

                node.set_blocks(node.blocks() + sectors);
            }
            else {
                if (current >= blocks || !v.read_block(current, data[depth])) {
                    ok = false;

                    break;
                }

                numbers[depth] = current;
            }

            if (depth == 0) {
                if (fresh[0])
                    store32(area + (direct_blocks + level - 1) * 4,
                            static_cast<u32>(numbers[0]));
            }
            else {
                store32(data[depth - 1] + indices[depth - 1] * 4,
                        static_cast<u32>(numbers[depth]));

                dirty[depth - 1] = true;
            }

            current = load32(data[depth] + index * 4);

            if (depth + 1 < level) {
                offset %= span;
                span /= pointers;
            }
        }

        if (ok && current != 0) {
            if (current >= blocks)
                ok = false;
            else
                physical = current;
        }
        else if (ok) {
            u64 allocated = 0;

            if (!alloc.alloc_block(allocated) || !representable(allocated)) {
                if (allocated != 0)
                    (void) alloc.free_block(allocated);

                ok = false;
            }
            else {
                store32(data[level - 1] + indices[level - 1] * 4,
                        static_cast<u32>(allocated));

                dirty[level - 1] = true;

                node.set_blocks(node.blocks() + sectors);

                data_block = allocated;
                physical   = allocated;
            }
        }

        bool published_data = false;
        bool published[max_levels]{};

        if (ok) {
            for (i32 depth = static_cast<i32>(level) - 1; depth >= 0; --depth) {
                if (!dirty[depth])
                    continue;

                if (!v.write_block(numbers[depth], data[depth])) {
                    ok = false;

                    break;
                }

                if (depth == static_cast<i32>(level) - 1) {
                    if (data_block != 0)
                        published_data = true;
                }
                else {
                    published[depth + 1] = true;
                }
            }
        }

        if (!ok) {
            const u64 count    = node.blocks();
            u64       rollback = 0;
            bool      leaked   = false;

            const auto release = [&](u64 block, bool is_published) {
                if (block == 0)
                    return;

                if (is_published) {
                    leaked = true;

                    return;
                }

                if (!alloc.free_block(block)) {
                    leaked = true;

                    return;
                }

                rollback += sectors;
            };

            release(data_block, published_data);

            for (u32 depth = 0; depth < level; ++depth) {
                if (fresh[depth])
                    release(numbers[depth], published[depth]);
            }

            node.set_blocks(count > rollback ? count - rollback : 0);

            if (fresh[0] && !published[0])
                store32(area + (direct_blocks + level - 1) * 4, 0);

            if (leaked)
                v.mark_failed();

            physical = 0;

            return false;
        }

        return true;
    }

    bool indirect::truncate(volume& v, space& alloc, inode_record& node, u64 new_size) {
        if (!v.writable())
            return false;

        const u32 block_size = v.block_size();

        if (block_size == 0 || block_size > sector_size_max || block_size % 4 != 0)
            return false;

        const u32 pointers = block_size / 4;
        if (pointers == 0)
            return false;

        const u64 sectors = block_size / 512;
        const u64 keep    = new_size / block_size + (new_size % block_size != 0 ? 1 : 0);

        u8* area = node.block_area();

        u64 freed = 0;

        u64  direct_drop[direct_blocks]{};
        u32  direct_drop_count = 0;
        u64  root_drop[max_levels]{};
        u32  root_drop_level[max_levels]{};
        u32  root_drop_count = 0;
        bool inode_changed   = false;

        if (node.blocks() != 0) {
            for (u32 index = 0; index < direct_blocks; ++index) {
                const u64 block = load32(area + index * 4);

                if (block == 0 || static_cast<u64>(index) < keep)
                    continue;

                if (!representable(block) || block >= v.blocks_count()) {
                    v.mark_failed();

                    return false;
                }

                store32(area + index * 4, 0);

                inode_changed = true;

                direct_drop[direct_drop_count++] = block;
            }

            u64 base = direct_blocks;
            u64 span = pointers;

            for (u32 level = 1; level <= max_levels; ++level) {
                const u64 block = load32(area + (direct_blocks + level - 1) * 4);
                if (block != 0) {
                    if (!representable(block) || block >= v.blocks_count()) {
                        v.mark_failed();

                        return false;
                    }

                    bool empty = false;

                    if (keep <= base) {
                        store32(area + (direct_blocks + level - 1) * 4, 0);

                        inode_changed = true;
                        empty         = true;
                    }
                    else if (!prune_node(v, alloc, block, level, base, keep, freed,
                                         sectors, empty)) {
                        return false;
                    }

                    if (empty) {
                        root_drop[root_drop_count]       = block;
                        root_drop_level[root_drop_count] = level;

                        ++root_drop_count;
                    }
                }

                base += span;

                if (span > ~u64{0} / pointers)
                    span = ~u64{0};
                else
                    span *= pointers;
            }
        }

        if (inode_changed && !v.write_inode(node)) {
            v.mark_failed();

            return false;
        }

        for (u32 index = 0; index < direct_drop_count; ++index) {
            if (!alloc.free_block(direct_drop[index])) {
                v.mark_failed();

                return false;
            }

            freed += sectors;
        }

        for (u32 index = 0; index < root_drop_count; ++index) {
            if (!free_tree(v, alloc, root_drop[index], root_drop_level[index], freed,
                           sectors)) {
                v.mark_failed();

                return false;
            }
        }

        node.set_blocks(node.blocks() > freed ? node.blocks() - freed : 0);
        node.set_size(new_size);

        return true;
    }

    bool indirect::free_all(volume& v, space& alloc, inode_record& node) {
        return truncate(v, alloc, node, 0);
    }

    u64 indirect::max_blocks(const volume& v) {
        const u32 pointers = v.block_size() / 4;
        if (pointers == 0)
            return 0;

        u64 total = direct_blocks;
        u64 span  = pointers;

        for (u32 level = 1; level <= max_levels; ++level) {
            if (total > ~u64{0} - span)
                return ~u64{0};

            total += span;

            if (span > ~u64{0} / pointers)
                span = ~u64{0};
            else
                span *= pointers;
        }

        return total;
    }
} // namespace astia::ext4
