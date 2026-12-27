#include <astia/api/errno.h>
#include <astia/dev/blk/partitions.hpp>

namespace astia::dev::blk {
    namespace {
        constexpr u32 mbr_signature_offset = 510;
        constexpr u32 mbr_entry_offset     = 446;
        constexpr u32 mbr_entry_size       = 16;
        constexpr u8  mbr_type_empty       = 0x00;
        constexpr u8  mbr_type_protective  = 0xEE;

        constexpr u32 gpt_header_lba       = 1;
        constexpr u32 gpt_entry_lba_offset = 72;
        constexpr u32 gpt_entry_count      = 80;
        constexpr u32 gpt_entry_size       = 84;
        constexpr u32 gpt_min_entry_size   = 128;
        constexpr u32 gpt_entry_start_lba  = 32;
        constexpr u32 gpt_entry_end_lba    = 40;

        u32 load32(const u8* p) {
            return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
                   (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
        }

        u64 load64(const u8* p) {
            return static_cast<u64>(load32(p)) | (static_cast<u64>(load32(p + 4)) << 32);
        }

        bool add_partition(partition_entry* entries, u32 capacity, u32& count, u64 offset,
                           u64 size, u64 limit) {
            if (count >= capacity || size == 0 || offset >= limit)
                return true;

            if (size > limit - offset)
                size = limit - offset;

            entries[count++] = {offset, size};

            return true;
        }

        u32 scan_gpt(blkdev& parent, partition_entry* entries, u32 capacity) {
            const u32 sector = parent.block_size();
            const u64 limit  = parent.size_bytes();

            u8 header[4096]{};

            if (sector < 512 || sector > sizeof header)
                return 0;

            if (parent.read(header, sector, static_cast<u64>(sector) * gpt_header_lba) !=
                static_cast<long>(sector))
                return 0;

            if (header[0] != 'E' || header[1] != 'F' || header[2] != 'I' ||
                header[3] != ' ')
                return 0;

            const u64 entry_lba = load64(header + gpt_entry_lba_offset);
            u32       count     = load32(header + gpt_entry_count);
            u32       size      = load32(header + gpt_entry_size);

            if (size < gpt_min_entry_size || size % 8 != 0)
                return 0;

            u32 found = 0;
            u8  block[4096]{};

            for (u32 index = 0; index < count && found < capacity; ++index) {
                const u64 byte_offset =
                    entry_lba * sector + static_cast<u64>(index) * size;
                const u64 block_offset = byte_offset & ~(static_cast<u64>(sector) - 1);
                const u32 within =
                    static_cast<u32>(byte_offset & (static_cast<u64>(sector) - 1));

                if (within + size > sector)
                    return found;

                if (parent.read(block, sector, block_offset) != static_cast<long>(sector))
                    return found;

                const u8* entry = block + within;

                bool used = false;

                for (u32 i = 0; i < 16; ++i) {
                    if (entry[i] != 0) {
                        used = true;

                        break;
                    }
                }

                if (!used)
                    continue;

                const u64 first = load64(entry + gpt_entry_start_lba);
                const u64 last  = load64(entry + gpt_entry_end_lba);

                if (last < first)
                    continue;

                const u64 offset = first * sector;
                const u64 length = (last - first + 1) * sector;

                (void) add_partition(entries, capacity, found, offset, length, limit);
            }

            return found;
        }

        u32 scan_mbr(blkdev& parent, partition_entry* entries, u32 capacity) {
            const u32 sector = parent.block_size();
            const u64 limit  = parent.size_bytes();

            if (sector < 512 || sector > 4096)
                return 0;

            u8 block[4096]{};

            if (parent.read(block, sector, 0) != static_cast<long>(sector))
                return 0;

            if (block[mbr_signature_offset] != 0x55 ||
                block[mbr_signature_offset + 1] != 0xAA)
                return 0;

            u32 found = 0;

            for (u32 index = 0; index < 4; ++index) {
                const u8* entry = block + mbr_entry_offset + index * mbr_entry_size;

                if (entry[4] == mbr_type_empty)
                    continue;

                if (entry[4] == mbr_type_protective)
                    return scan_gpt(parent, entries, capacity);

                const u64 first  = load32(entry + 8);
                const u64 length = load32(entry + 12);

                if (first == 0 || length == 0)
                    continue;

                (void) add_partition(entries, capacity, found, first * sector,
                                     length * sector, limit);
            }

            return found;
        }
    } // namespace

    u32 scan_partitions(blkdev& parent, partition_entry* entries, u32 capacity) {
        if (entries == nullptr || capacity == 0)
            return 0;

        return scan_mbr(parent, entries, capacity);
    }

    bool partition_set::publish(blkdev& parent, const char* base_name,
                                hw::owner_id owner) {
        withdraw();

        if (base_name == nullptr || base_name[0] == '\0')
            return false;

        _parent = &parent;
        _owner  = owner;
        _bound  = true;

        u32 length = 0;

        while (base_name[length] != '\0' && length + 1 < sizeof _base) {
            _base[length] = base_name[length];

            ++length;
        }

        _base[length] = '\0';

        return populate();
    }

    bool partition_set::rescan() {
        if (!_bound || _parent == nullptr)
            return false;

        return populate();
    }

    bool partition_set::populate() {
        withdraw_nodes();

        partition_entry entries[max_partitions]{};

        const u32 found = scan_partitions(*_parent, entries, max_partitions);

        for (u32 i = 0; i < found; ++i) {
            auto block =
                mm::share<partition>(*_parent, entries[i].offset, entries[i].size);
            if (!block)
                break;

            mm::shptr<device> block_owner = block;
            auto              file        = make_device_file(block_owner, _owner);
            if (!file)
                break;

            slot& current = _slots[_count];

            current.block = static_cast<mm::shptr<partition>&&>(block);
            current.file  = file;

            u32 length = 0;

            while (_base[length] != '\0' && length + 3 < sizeof current.name) {
                current.name[length] = _base[length];

                ++length;
            }

            current.name[length++] = 'p';

            char digits[4]{};
            u32  digit_count = 0;
            u32  value       = i + 1;

            do {
                digits[digit_count++] = static_cast<char>('0' + value % 10);
                value /= 10;
            } while (value != 0);

            for (u32 d = 0; d < digit_count; ++d) {
                current.name[length + d] = digits[digit_count - 1 - d];
            }

            length += digit_count;
            current.name[length] = '\0';

            fs::device_node_descriptor node{};

            node.name        = current.name;
            node.node        = current.file;
            node.type        = fs::file_type::block;
            node.permissions = fs::default_block_device_permissions;

            if (fs::register_device_node(node, current.node) < 0) {
                current.file->detach();

                current.file  = {};
                current.block = {};

                break;
            }

            ++_count;
        }

        if (_count != found) {
            withdraw_nodes();

            return false;
        }

        return true;
    }

    void partition_set::withdraw_nodes() {
        for (u32 i = _count; i != 0; --i) {
            slot& current = _slots[i - 1];

            if (current.node.valid())
                (void) fs::unregister_device_node(current.node);

            if (current.file)
                current.file->detach();

            current = {};
        }

        _count = 0;
    }

    void partition_set::withdraw() {
        withdraw_nodes();

        _parent  = nullptr;
        _owner   = {};
        _base[0] = '\0';
        _bound   = false;
    }
    bool partitioner::publish(blkdev& parent, const char* base_name, hw::owner_id owner) {
        for (u32 index = 0; index < max_devices; ++index) {
            slot& current = _slots[index];

            if (current.parent != &parent)
                continue;

            return current.partitions.publish(parent, base_name, owner);
        }

        if (_count == max_devices)
            return false;

        for (u32 index = 0; index < max_devices; ++index) {
            slot& current = _slots[index];

            if (current.parent != nullptr)
                continue;

            if (!current.partitions.publish(parent, base_name, owner))
                return false;

            current.parent = &parent;
            ++_count;

            return true;
        }

        return false;
    }

    bool partitioner::rescan(blkdev& parent) {
        for (slot& current : _slots) {
            if (current.parent == &parent)
                return current.partitions.rescan();
        }

        return false;
    }

    bool partitioner::withdraw(blkdev& parent) {
        for (slot& current : _slots) {
            if (current.parent != &parent)
                continue;

            current.partitions.withdraw();
            current.parent = nullptr;
            --_count;

            return true;
        }

        return false;
    }

    void partitioner::withdraw_all() {
        for (slot& current : _slots) {
            if (current.parent == nullptr)
                continue;

            current.partitions.withdraw();
            current.parent = nullptr;
        }

        _count = 0;
    }
} // namespace astia::dev::blk
