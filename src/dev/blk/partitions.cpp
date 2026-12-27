#include <astia/api/errno.h>
#include <astia/atomic.hpp>
#include <astia/core/context.hpp>
#include <astia/dev/blk/partitions.hpp>
#include <astia/sysvars.hpp>

#include "partitioner.hpp"

namespace astia::dev::blk {
    namespace {
        astia::atomic<u32>& max_per_device() {
            static astia::atomic<u32> value{16};

            static const bool registered =
                astia::sysvars::register_u32("dev.blk.partitions.max_per_device", &value);

            (void) registered;

            return value;
        }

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

        const u32 limit = max_per_device().load(astia::memory_order::acquire);
        if (limit == 0)
            return true;

        auto* entries = new partition_entry[limit];
        if (entries == nullptr)
            return false;

        const u32 found = scan_partitions(*_parent, entries, limit);

        for (u32 i = 0; i < found; ++i) {
            auto block =
                mm::share<partition>(*_parent, entries[i].offset, entries[i].size);
            if (!block)
                break;

            mm::shptr<device> block_owner = block;
            auto              file        = make_device_file(block_owner, _owner);
            if (!file)
                break;

            auto* current = new slot{};
            if (current == nullptr)
                break;

            current->block = static_cast<mm::shptr<partition>&&>(block);
            current->file  = file;

            u32 length = 0;

            while (_base[length] != '\0' && length + 3 < sizeof current->name) {
                current->name[length] = _base[length];

                ++length;
            }

            current->name[length++] = 'p';

            char digits[24]{};
            u32  digit_count = 0;
            u32  value       = i + 1;

            do {
                digits[digit_count++] = static_cast<char>('0' + value % 10);
                value /= 10;
            } while (value != 0);

            for (u32 d = 0; d < digit_count; ++d) {
                current->name[length + d] = digits[digit_count - 1 - d];
            }

            length += digit_count;
            current->name[length] = '\0';

            fs::device_node_descriptor node{};

            node.name        = current->name;
            node.node        = current->file;
            node.type        = fs::file_type::block;
            node.permissions = fs::default_block_device_permissions;

            if (fs::register_device_node(node, current->node) < 0) {
                current->file->detach();
                delete current;

                break;
            }

            current->next = _head;
            _head         = current;

            ++_count;
        }

        delete[] entries;

        if (_count != found) {
            withdraw_nodes();

            return false;
        }

        return true;
    }

    void partition_set::withdraw_nodes() {
        while (_head != nullptr) {
            slot* current = _head;

            _head = current->next;

            if (current->node.valid())
                (void) fs::unregister_device_node(current->node);

            if (current->file)
                current->file->detach();

            delete current;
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
        for (slot* current = _head; current != nullptr; current = current->next) {
            if (current->parent == &parent)
                return current->partitions.publish(parent, base_name, owner);
        }

        auto* current = new slot{};

        if (current == nullptr ||
            !current->partitions.publish(parent, base_name, owner)) {
            delete current;

            return false;
        }

        current->parent = &parent;
        current->next   = _head;
        _head           = current;

        ++_count;

        return true;
    }

    bool partitioner::rescan(blkdev& parent) {
        for (slot* current = _head; current != nullptr; current = current->next) {
            if (current->parent == &parent)
                return current->partitions.rescan();
        }

        return false;
    }

    u32 partitioner::count(const blkdev& parent) const {
        for (const slot* current = _head; current != nullptr; current = current->next) {
            if (current->parent == &parent)
                return current->partitions.count();
        }

        return 0;
    }

    bool partitioner::withdraw(blkdev& parent) {
        slot** link = &_head;

        while (*link != nullptr) {
            slot* current = *link;

            if (current->parent == &parent) {
                current->partitions.withdraw();

                *link = current->next;

                delete current;
                --_count;

                return true;
            }

            link = &current->next;
        }

        return false;
    }

    void partitioner::withdraw_all() {
        while (_head != nullptr) {
            slot* current = _head;

            _head = current->next;

            current->partitions.withdraw();
            delete current;
        }

        _count = 0;
    }

    namespace {
        struct partitioner_published
            : evt::handler<partitioner_published, blkdev_published> {
            static void handle(blkdev& block, const char* name, hw::owner_id owner,
                               bool& result) {
                auto* context = block.context();

                result = context != nullptr && context->blk_partitioner != nullptr &&
                         context->blk_partitioner->publish(block, name, owner);
                if (result)
                    block.set_partition_presence(context->blk_partitioner->count(block) !=
                                                 0);
            }
        };

        struct partitioner_reconfigured
            : evt::handler<partitioner_reconfigured, blkdev_reconfigured> {
            static void handle(blkdev& block, u64, u32, u64, u32) {
                auto* context = block.context();

                if (context != nullptr && context->blk_partitioner != nullptr)
                    if (context->blk_partitioner->rescan(block))
                        block.set_partition_presence(
                            context->blk_partitioner->count(block) != 0);
            }
        };

        struct partitioner_partscan
            : evt::handler<partitioner_partscan, blkdev_partscan> {
            static void handle(blkdev& block, bool& result) {
                auto* context = block.context();

                result = context != nullptr && context->blk_partitioner != nullptr &&
                         context->blk_partitioner->rescan(block);
                if (result)
                    block.set_partition_presence(context->blk_partitioner->count(block) !=
                                                 0);
            }
        };

        struct partitioner_withdrawn
            : evt::handler<partitioner_withdrawn, blkdev_withdrawn> {
            static void handle(blkdev& block, const char*) {
                auto* context = block.context();

                if (context != nullptr && context->blk_partitioner != nullptr)
                    (void) context->blk_partitioner->withdraw(block);

                block.set_partition_presence(false);
            }
        };
    } // namespace
} // namespace astia::dev::blk
