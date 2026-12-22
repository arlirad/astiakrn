#include "mmu.hpp"

#include "board.hpp"
#include "tsb_defs.h"

namespace astia::arch::sparc64::mmu {
    namespace {
        // MMU ASIs (UltraSPARC-IIi User's Manual, table 15-12).
        constexpr astia::u32 dmmu       = 0x58;
        constexpr astia::u32 immu       = 0x50;
        constexpr astia::u32 dmmu_demap = 0x5f;
        constexpr astia::u32 immu_demap = 0x57;

        constexpr astia::u64 tag_access_address   = 0x30;
        constexpr astia::u64 tsb_register_address = 0x28;

        // TTE data fields (section 15.2).
        constexpr astia::u64 tte_valid          = 1ull << 63;
        constexpr astia::u64 tte_lock           = 1ull << 6;
        constexpr astia::u64 tte_cacheable_phys = 1ull << 5;
        constexpr astia::u64 tte_cacheable_virt = 1ull << 4;
        constexpr astia::u64 tte_side_effect    = 1ull << 3;
        constexpr astia::u64 tte_privileged     = 1ull << 2;
        constexpr astia::u64 tte_writable       = 1ull << 1;

        constexpr astia::u64 tte_physical_mask = 0x1fffffffe000ull;

        // Two-way set-associative TSB.  The hardware pointer assumes a
        // direct-mapped TSB of `tsb_entries` 16-byte TTEs (tag at +0, data at
        // +8); way 1 lives one TSB-register-size above way 0 and the miss
        // handlers check it after a way-0 tag mismatch.
        constexpr astia::u32 tsb_entries    = TSB_ENTRIES;
        constexpr astia::u32 tsb_ways       = TSB_WAYS;
        constexpr astia::u64 tsb_way_bytes  = TSB_WAY_BYTES;
        constexpr astia::u64 tsb_bytes      = tsb_way_bytes * tsb_ways;
        constexpr astia::u64 tsb_size_field = TSB_SIZE_FIELD;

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

        // The TSB is addressed through the physical-bypass ASI: filling it
        // must never depend on the TSB's own translations.
        [[nodiscard]] [[gnu::always_inline]] inline astia::u64
        bypass_load(astia::u64 virtual_address, astia::u64 load_delta) {
            astia::u64 value = 0;

            __asm__ volatile("ldxa [%1] 0x15, %0"
                             : "=r"(value)
                             : "r"(virtual_address - load_delta)
                             : "memory");

            return value;
        }

        [[gnu::always_inline]] inline void bypass_store(astia::u64 virtual_address,
                                                        astia::u64 load_delta,
                                                        astia::u64 value) {
            __asm__ volatile("stxa %0, [%1] 0x15"
                             :
                             : "r"(value), "r"(virtual_address - load_delta)
                             : "memory");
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
            // V9 size field (bits 62:61): 0=8K, 1=64K, 2=512K, 3=4M, i.e.
            // each step multiplies the page size by eight.
            return page_size_8k << (((tte >> 61) & 0x3) * 3);
        }

        [[nodiscard]] [[gnu::always_inline]] inline astia::u64
        make_tte(astia::u64 physical_address, astia::u64 page_size, page_kind kind,
                 bool user) {
            const astia::u64 page_mask     = page_size - 1;
            const astia::u64 page_physical = physical_address & ~page_mask;

            // Deliberately without the lock bit: TSB entries are demand-filled
            // into the TLB, and a fill that locks would permanently consume a
            // TLB slot for every page ever touched - once all 64 are locked the
            // MMU silently drops every further fill and the CPU livelocks.
            // Only the explicit trap-path pins (map/lock_region) lock.
            //
            // A user page must not carry the privileged bit: the hardware
            // raises an access fault when ring 3 fetches a supervisor page.
            astia::u64 tte = tte_valid | (size_field(page_size) << 61) |
                             (page_physical & tte_physical_mask) | tte_writable;

            if (!user)
                tte |= tte_privileged;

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
        [[nodiscard]] [[gnu::always_inline]] inline slot read_slot(astia::u32 index) {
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

        [[nodiscard]] [[gnu::always_inline]] inline bool
        overlaps(const slot& entry, astia::u64 start, astia::u64 end) {
            if (!entry.valid || entry.size == 0)
                return false;

            return entry.address < end && start < entry.address + entry.size;
        }

        [[nodiscard]] [[gnu::always_inline]] inline bool
        reserved_for(const slot& entry, const address_range* ranges, astia::u32 count) {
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
            const astia::u64 index = (virtual_address >> 13) & (tsb_entries - 1);

            return (index + static_cast<astia::u64>(way) * tsb_entries) * 2;
        }
    } // namespace

    bool prepare_tsb(astia::u64 virtual_start, astia::u64 virtual_end,
                     astia::u64 load_delta) {
        const astia::u64 page_mask = page_size_8k - 1;

        for (astia::u64 address = virtual_start & ~page_mask; address < virtual_end;
             address += page_size_8k) {
            if (!tsb_add_mapping(address, address - load_delta, page_kind::normal,
                                 load_delta))
                return false;
        }

        const astia::u64 tsb_start = tsb_address();

        for (astia::u64 address = tsb_start & ~page_mask; address < tsb_start + tsb_bytes;
             address += page_size_8k) {
            if (!tsb_add_mapping(address, address - load_delta, page_kind::normal,
                                 load_delta))
                return false;
        }

        return true;
    }

    astia::u64 tsb_register_value() {
        return (tsb_address() & ~(page_size_8k - 1)) | tsb_size_field;
    }

    bool tsb_add_mapping(astia::u64 virtual_address, astia::u64 physical_address,
                         page_kind kind, astia::u64 load_delta, bool user) {
        // TTE tag: context<12:0> at 60:48, VA<63:22> at 41:0 (the Tag Target
        // register has the same shape, so the miss handler can XOR them).
        // Kernel accesses run in the firmware's context, which Tag Access
        // reports as 0 (the nucleus context); the primary-context register
        // reads 0x1fff on this firmware and is not what the MMU compares.
        const astia::u64 tag = virtual_address >> 22;
        const astia::u64 tte = make_tte(physical_address, page_size_8k, kind, user);

        // Way 1 is the pinned kernel set: kernel mappings always win there and
        // a user address space can never displace them (#857).  User mappings
        // keep the second chance the hardware TSB would give them: way 0
        // first, then way 1 only while no kernel entry occupies it.
        for (astia::u32 way = user ? 0 : tsb_ways - 1; way < tsb_ways; ++way) {
            const astia::u64 slot =
                tsb_address() + tsb_word_index(virtual_address, way) * 8;
            const astia::u64 old = bypass_load(slot, load_delta);

            if (old != 0 && old != 1 && old != tag && user)
                continue;

            bypass_store(slot, load_delta, tag);
            bypass_store(slot + 8, load_delta, tte);

            // A kernel mapping evicted an entry: drop the stale TLB entry too.
            if (old != 0 && old != 1 && old != tag)
                demap(virtual_address);

            return true;
        }

        return false;
    }

    astia::u64 read_tsb_register(bool instruction) {
        if (instruction)
            return asi_load<immu>(tsb_register_address);

        return asi_load<dmmu>(tsb_register_address);
    }

    void write_tsb_register(bool instruction, astia::u64 value) {
        if (instruction)
            asi_store<immu>(tsb_register_address, value);
        else
            asi_store<dmmu>(tsb_register_address, value);

        __asm__ volatile("membar #Sync" : : : "memory");
    }

    void demap(astia::u64 virtual_address) {
        asi_store<dmmu_demap>(virtual_address, 0);
        asi_store<immu_demap>(virtual_address, 0);
        __asm__ volatile("membar #Sync" : : : "memory");
    }

    void tsb_remove_mapping(astia::u64 virtual_address, astia::u64 load_delta) {
        // Only clear slots that hold this VA's tag: two VAs 512 MiB apart share
        // a TSB index, and blindly clearing both ways would drop the other
        // mapping (e.g. a pinned kernel entry) from the table.
        const astia::u64 tag = virtual_address >> 22;

        for (astia::u32 way = 0; way < tsb_ways; ++way) {
            const astia::u64 slot =
                tsb_address() + tsb_word_index(virtual_address, way) * 8;

            if (bypass_load(slot, load_delta) != tag)
                continue;

            bypass_store(slot, load_delta, 0);
            bypass_store(slot + 8, load_delta, 0);
        }

        demap(virtual_address);
    }

    astia::u64 tsb_address() {
        return reinterpret_cast<astia::u64>(&tsb.words[0]);
    }

    bool map(astia::u32 index, astia::u64 virtual_address, astia::u64 physical_address,
             astia::u64 page_size, page_kind kind) {
        if (index >= tlb_entries)
            return false;

        if (size_field(page_size) == ~astia::u64{0})
            return false;

        const astia::u64 page_mask = page_size - 1;

        if ((virtual_address & page_mask) != (physical_address & page_mask))
            return false;

        const astia::u64 page_virtual  = virtual_address & ~page_mask;
        const astia::u64 page_physical = physical_address & ~page_mask;
        const astia::u64 tte = make_tte(page_physical, page_size, kind, false) | tte_lock;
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

    astia::u32 find_replaceable_index(const address_range* ranges, astia::u32 count) {
        for (astia::u32 index = 0; index < tlb_entries; ++index) {
            const slot d = read_slot<0x5e, 0x5d>(index);
            const slot i = read_slot<0x56, 0x55>(index);

            if (!reserved_for(d, ranges, count) && !reserved_for(i, ranges, count))
                return index;
        }

        return tlb_entries;
    }

    bool lock_region(astia::u64 start, astia::u64 end, astia::u64 load_delta,
                     address_range protected_range) {
        const astia::u64 page_mask = page_size_8k - 1;

        for (astia::u64 address = start & ~page_mask; address < end;
             address += page_size_8k) {
            for (astia::u32 mmu_index = 0; mmu_index < 2; ++mmu_index) {
                bool locked = false;

                for (astia::u32 index = 0; index < tlb_entries; ++index) {
                    const slot entry = mmu_index == 0 ? read_slot<0x5e, 0x5d>(index)
                                                      : read_slot<0x56, 0x55>(index);

                    if (!overlaps(entry, address, address + page_size_8k))
                        continue;

                    // Keep the original tag: an entry may cover a larger page.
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

                const astia::u32 index = find_replaceable_index(&protected_range, 1);
                if (index >= tlb_entries)
                    return false;

                const astia::u64 tte = make_tte(address - load_delta, page_size_8k,
                                                page_kind::normal, false) |
                                       tte_lock;

                if (mmu_index == 0) {
                    asi_store<dmmu>(tag_access_address, address);
                    asi_store<0x5d>(static_cast<astia::u64>(index) << 3, tte);
                }
                else {
                    asi_store<immu>(tag_access_address, address);
                    asi_store<0x55>(static_cast<astia::u64>(index) << 3, tte);
                }
            }
        }

        __asm__ volatile("membar #Sync" : : : "memory");

        return true;
    }
} // namespace astia::arch::sparc64::mmu
