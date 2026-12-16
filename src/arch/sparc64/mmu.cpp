#include "mmu.hpp"

#include "board.hpp"
#include "serial.hpp"

namespace astia::arch::sparc64::mmu {
    namespace {
        // MMU ASIs (UltraSPARC-IIi User's Manual, table 15-12).
        constexpr astia::u32 dmmu = 0x58;
        constexpr astia::u32 immu = 0x50;
        constexpr astia::u32 dmmu_demap = 0x5f;
        constexpr astia::u32 immu_demap = 0x57;

        constexpr astia::u64 tag_access_address = 0x30;
        constexpr astia::u64 tsb_register_address = 0x28;
        constexpr astia::u64 primary_context_address = 0x8;

        // TTE data fields (section 15.2).
        constexpr astia::u64 tte_valid = 1ull << 63;
        constexpr astia::u64 tte_lock = 1ull << 6;
        constexpr astia::u64 tte_cacheable_phys = 1ull << 5;
        constexpr astia::u64 tte_cacheable_virt = 1ull << 4;
        constexpr astia::u64 tte_side_effect = 1ull << 3;
        constexpr astia::u64 tte_privileged = 1ull << 2;
        constexpr astia::u64 tte_writable = 1ull << 1;

        constexpr astia::u64 tte_physical_mask = 0x1fffffffe000ull;

        // Two-way set-associative TSB.  The hardware pointer assumes a
        // direct-mapped TSB of `tsb_entries` 16-byte TTEs (tag at +0, data at
        // +8); way 1 lives one TSB-register-size above way 0 and the miss
        // handlers check it after a way-0 tag mismatch.
        constexpr astia::u32 tsb_entries = 2048;
        constexpr astia::u32 tsb_ways = 2;
        constexpr astia::u64 tsb_way_bytes = tsb_entries * 16;
        constexpr astia::u64 tsb_bytes = tsb_way_bytes * tsb_ways;
        constexpr astia::u64 tsb_size_field = 2; // 512 << 2 == 2048 entries

        struct tsb_storage {
            alignas(tsb_bytes) astia::u64 words[tsb_entries * tsb_ways * 2];
        };

        // Forced into .data: the pre-MMU stage can only reach file-backed
        // sections covered by the firmware mapping.
        __attribute__((section(".data"))) tsb_storage tsb = {{1}};

        template <astia::u32 Asi>
        [[gnu::always_inline]] inline void asi_store(astia::u64 address,
                                                    astia::u64 value) {
            __asm__ volatile("stxa %0, [%1] %2"
                             :
                             : "r"(value), "r"(address), "i"(Asi)
                             : "memory");
        }

        template <astia::u32 Asi>
        [[nodiscard]] [[gnu::always_inline]] inline astia::u64
        asi_load(astia::u64 address) {
            astia::u64 value = 0;

            __asm__ volatile("ldxa [%1] %2, %0"
                             : "=r"(value)
                             : "r"(address), "i"(Asi)
                             : "memory");

            return value;
        }

        [[nodiscard]] [[gnu::always_inline]] inline astia::u64
        size_field(astia::u64 page_size) {
            switch (page_size) {
            case page_size_8k:
                return 0;
            case 0x10000:
                return 1;
            case 0x80000:
                return 2;
            case page_size_4m:
                return 3;
            default:
                return ~astia::u64{0};
            }
        }

        [[nodiscard]] [[gnu::always_inline]] inline astia::u64
        page_size_from_tte(astia::u64 tte) {
            return page_size_8k << (((tte >> 61) & 0x3) * 2);
        }

        [[nodiscard]] [[gnu::always_inline]] inline astia::u64
        make_tte(astia::u64 physical_address, astia::u64 page_size,
                 page_kind kind) {
            const astia::u64 page_mask = page_size - 1;
            const astia::u64 page_physical = physical_address & ~page_mask;

            astia::u64 tte = tte_valid | (size_field(page_size) << 61) |
                             (page_physical & tte_physical_mask) | tte_lock |
                             tte_privileged | tte_writable;

            if (kind == page_kind::device)
                tte |= tte_side_effect;
            else
                tte |= tte_cacheable_phys | tte_cacheable_virt;

            return tte;
        }

        struct slot {
            astia::u64 tag     = 0;
            astia::u64 tte     = 0;
            astia::u64 address = 0; // page base of the mapped range
            astia::u64 size    = 0;
            bool       valid   = false;
        };

        template <astia::u32 TagRead, astia::u32 DataAccess>
        [[nodiscard]] [[gnu::always_inline]] inline slot read_slot(
            astia::u32 index) {
            const astia::u64 address = static_cast<astia::u64>(index) << 3;
            const astia::u64 tag     = asi_load<TagRead>(address);
            slot             entry{};

            if (tag == 0)
                return entry;

            entry.tag = tag;
            entry.tte = asi_load<DataAccess>(address);

            // The Tag Access register takes the full VA; context is in the
            // low 13 bits and is zero for this port.
            entry.address = tag & ~(page_size_8k - 1);
            entry.size    = page_size_from_tte(entry.tte);
            entry.valid   = (entry.tte & tte_valid) != 0;

            return entry;
        }

        [[nodiscard]] [[gnu::always_inline]] inline bool overlaps(
            const slot& entry, astia::u64 start, astia::u64 end) {
            if (!entry.valid || entry.size == 0)
                return false;

            return entry.address < end && start < entry.address + entry.size;
        }

        [[nodiscard]] [[gnu::always_inline]] inline bool reserved_for(
            const slot& entry, const address_range* ranges, astia::u32 count) {
            if (!entry.valid)
                return false;

            for (astia::u32 index = 0; index < count; ++index) {
                if (overlaps(entry, ranges[index].start, ranges[index].end))
                    return true;
            }

            return false;
        }

        [[nodiscard]] astia::u64 tsb_word_index(astia::u64 virtual_address,
                                                astia::u32 way) {
            const astia::u64 index =
                (virtual_address >> 13) & (tsb_entries - 1);

            return (index + static_cast<astia::u64>(way) * tsb_entries) * 2;
        }
    } // namespace

    bool initialize_tsb(astia::u64 virtual_start, astia::u64 virtual_end,
                        astia::u64 load_delta) {
        const astia::u64 page_mask = page_size_8k - 1;

        for (astia::u64 address = virtual_start & ~page_mask;
             address < virtual_end; address += page_size_8k) {
            if (!tsb_add_mapping(address, address - load_delta, page_kind::normal))
                return false;
        }

        const astia::u64 tsb_start = tsb_address();

        for (astia::u64 address = tsb_start & ~page_mask;
             address < tsb_start + tsb_bytes; address += page_size_8k) {
            if (!tsb_add_mapping(address, address - load_delta, page_kind::normal))
                return false;
        }

        const astia::u64 serial_page =
            astia::plat::sparc64_sun4u::serial_base & ~page_mask;

        if (!tsb_add_mapping(serial_page, serial_page, page_kind::device))
            return false;

        const astia::u64 tsb_register = (tsb_start & ~page_mask) | tsb_size_field;

        asi_store<dmmu>(tsb_register_address, tsb_register);
        asi_store<immu>(tsb_register_address, tsb_register);
        __asm__ volatile("membar #Sync" : : : "memory");

        return true;
    }

    bool tsb_add_mapping(astia::u64 virtual_address, astia::u64 physical_address,
                         page_kind kind) {
        const astia::u64 tag = virtual_address >> 22;
        const astia::u64 tte = make_tte(physical_address, page_size_8k, kind);

        for (astia::u32 way = 0; way < tsb_ways; ++way) {
            const astia::u64 slot = tsb_word_index(virtual_address, way);

            if (tsb.words[slot] == 0 || tsb.words[slot] == 1 ||
                (tsb.words[slot] >> 22) == tag) {
                tsb.words[slot] = tag;
                tsb.words[slot + 1] = tte;

                return true;
            }
        }

        return false;
    }

    astia::u64 primary_context() {
        return asi_load<dmmu>(primary_context_address) & 0x1fff;
    }

    astia::u64 tsb_tag_for(astia::u64 virtual_address) {
        return tsb.words[tsb_word_index(virtual_address, 0)];
    }

    astia::u64 tsb_address() {
        return reinterpret_cast<astia::u64>(&tsb.words[0]);
    }

    bool map(astia::u32 index, astia::u64 virtual_address,
             astia::u64 physical_address, astia::u64 page_size, page_kind kind) {
        if (index >= tlb_entries)
            return false;

        if (size_field(page_size) == ~astia::u64{0})
            return false;

        const astia::u64 page_mask = page_size - 1;

        if ((virtual_address & page_mask) != (physical_address & page_mask))
            return false;

        const astia::u64 page_virtual = virtual_address & ~page_mask;
        const astia::u64 page_physical = physical_address & ~page_mask;
        const astia::u64 tte = make_tte(page_physical, page_size, kind);
        const astia::u64 index_address = static_cast<astia::u64>(index) << 3;

        asi_store<dmmu_demap>(page_virtual, 0);
        asi_store<immu_demap>(page_virtual, 0);
        __asm__ volatile("membar #Sync" : : : "memory");

        asi_store<dmmu>(tag_access_address, page_virtual);
        asi_store<0x5d>(index_address, tte);

        asi_store<immu>(tag_access_address, page_virtual);
        asi_store<0x55>(index_address, tte);

        __asm__ volatile("membar #Sync" : : : "memory");

        return true;
    }

    astia::u32 find_replaceable_index(const address_range* ranges,
                                      astia::u32 count) {
        for (astia::u32 index = 0; index < tlb_entries; ++index) {
            const slot d = read_slot<0x5e, 0x5d>(index);
            const slot i = read_slot<0x56, 0x55>(index);

            if (!reserved_for(d, ranges, count) &&
                !reserved_for(i, ranges, count))
                return index;
        }

        return tlb_entries;
    }

    bool lock_pages(const address_range* ranges, astia::u32 count,
                    astia::u64 load_delta) {
        const astia::u64 page_mask = page_size_8k - 1;

        for (astia::u32 range = 0; range < count; ++range) {
            for (astia::u64 address = ranges[range].start & ~page_mask;
                 address < ranges[range].end; address += page_size_8k) {
                const astia::u64 physical = address - load_delta;

                for (astia::u32 mmu_index = 0; mmu_index < 2; ++mmu_index) {
                    bool locked = false;

                    serial::write("lock: ");
                    serial::write_hex(address, 16);
                    serial::write(mmu_index == 0 ? " D" : " I");
                    serial::write_line("");

                    for (astia::u32 index = 0; index < tlb_entries; ++index) {
                        const slot entry =
                            mmu_index == 0 ? read_slot<0x5e, 0x5d>(index)
                                           : read_slot<0x56, 0x55>(index);

                        if (!overlaps(entry, address, address + page_size_8k))
                            continue;

                        // Keep the original tag: an entry may cover a larger
                        // page than the one being locked.
                        if (mmu_index == 0) {
                            asi_store<dmmu>(tag_access_address, entry.tag);
                            asi_store<0x5d>(static_cast<astia::u64>(index) << 3,
                                            entry.tte | tte_lock);
                        }
                        else {
                            asi_store<immu>(tag_access_address, entry.tag);
                            asi_store<0x55>(static_cast<astia::u64>(index) << 3,
                                            entry.tte | tte_lock);
                        }

                        locked = true;

                        break;
                    }

                    if (locked)
                        continue;

                    const astia::u32 index =
                        find_replaceable_index(ranges, count);
                    if (index >= tlb_entries) {
                        serial::write("lock: no slot for ");
                        serial::write_hex(address, 16);
                        serial::write(mmu_index == 0 ? " D" : " I");
                        serial::write_line("");

                        return false;
                    }

                    if (mmu_index == 0) {
                        asi_store<dmmu>(tag_access_address, address);
                        asi_store<0x5d>(static_cast<astia::u64>(index) << 3,
                                        make_tte(physical, page_size_8k,
                                                 page_kind::normal));
                    }
                    else {
                        asi_store<immu>(tag_access_address, address);
                        asi_store<0x55>(static_cast<astia::u64>(index) << 3,
                                        make_tte(physical, page_size_8k,
                                                 page_kind::normal));
                    }
                }
            }
        }

        __asm__ volatile("membar #Sync" : : : "memory");

        return true;
    }

    astia::u64 data_tag(astia::u32 index) {
        if (index >= tlb_entries)
            return 0;

        return asi_load<0x5e>(static_cast<astia::u64>(index) << 3);
    }

    astia::u64 instruction_tag(astia::u32 index) {
        if (index >= tlb_entries)
            return 0;

        return asi_load<0x56>(static_cast<astia::u64>(index) << 3);
    }

    astia::u64 data_entry(astia::u32 index) {
        if (index >= tlb_entries)
            return 0;

        return asi_load<0x5d>(static_cast<astia::u64>(index) << 3);
    }
} // namespace astia::arch::sparc64::mmu
