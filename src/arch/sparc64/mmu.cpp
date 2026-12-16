#include "mmu.hpp"

// Linker-defined image boundaries.
extern "C" char __text_end[];
extern "C" char __rodata_start[];
extern "C" char __data_start[];
extern "C" char __bss_start[];

namespace astia::arch::sparc64::mmu {
    namespace {
        // MMU ASIs (UltraSPARC-IIi User's Manual, table 15-12).
        constexpr astia::u32 dmmu_tag_access = 0x58;
        constexpr astia::u32 dmmu_data_access = 0x5d;
        constexpr astia::u32 dmmu_tag_read = 0x5e;
        constexpr astia::u32 dmmu_demap = 0x5f;

        constexpr astia::u32 immu_tag_access = 0x50;
        constexpr astia::u32 immu_data_access = 0x55;
        constexpr astia::u32 immu_tag_read = 0x56;
        constexpr astia::u32 immu_demap = 0x57;

        constexpr astia::u64 tag_access_address = 0x30;

        // TTE data fields (section 15.2).
        constexpr astia::u64 tte_valid = 1ull << 63;
        constexpr astia::u64 tte_lock = 1ull << 6;
        constexpr astia::u64 tte_cacheable_phys = 1ull << 5;
        constexpr astia::u64 tte_cacheable_virt = 1ull << 4;
        constexpr astia::u64 tte_side_effect = 1ull << 3;
        constexpr astia::u64 tte_privileged = 1ull << 2;
        constexpr astia::u64 tte_writable = 1ull << 1;
        constexpr astia::u64 tte_physical_mask = 0x1fffffffe000ull;

        // The Tag Access register takes the missing VA itself (the MMU
        // rearranges it into the TSB tag); context lives in bits 12:0.
        [[nodiscard]] [[gnu::always_inline]] inline astia::u64
        tag_to_va(astia::u64 tag) {
            return tag & ~(page_size_8k - 1);
        }

        // OpenBIOS and its trap handlers live in the top of the address
        // space and stay resident until the port's own table is active.
        constexpr astia::u64 firmware_floor = 0xf0000000;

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
            slot             entry{};

            entry.tag = asi_load<TagRead>(address);

            if (entry.tag == 0)
                return entry;

            entry.tte     = asi_load<DataAccess>(address);
            entry.address = tag_to_va(entry.tag);
            entry.size    = page_size_from_tte(entry.tte);
            entry.valid   = (entry.tte & tte_valid) != 0;

            return entry;
        }

        [[nodiscard]] [[gnu::always_inline]] inline bool overlaps(
            const slot& entry, astia::u64 start, astia::u64 end) {
            if (!entry.valid || entry.size == 0)
                return false;

            const astia::u64 entry_end = entry.address + entry.size;

            return entry.address < end && start < entry_end;
        }

        [[nodiscard]] [[gnu::always_inline]] inline bool reserved_for(
            const slot& entry, astia::u64 protected_start,
            astia::u64 protected_end) {
            if (!entry.valid)
                return false;

            return overlaps(entry, protected_start, protected_end) ||
                   entry.address >= firmware_floor;
        }
    } // namespace

    astia::u32 find_replaceable_index(astia::u64 protected_start,
                                      astia::u64 protected_end) {
        for (astia::u32 index = 0; index < tlb_entries; ++index) {
            const slot d = read_slot<dmmu_tag_read, dmmu_data_access>(index);
            const slot i = read_slot<immu_tag_read, immu_data_access>(index);

            if (!reserved_for(d, protected_start, protected_end) &&
                !reserved_for(i, protected_start, protected_end))
                return index;
        }

        return tlb_entries;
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

        // One entry per page: remove any firmware entry for it first.  The
        // caller guarantees the page is not in active use.
        asi_store<dmmu_demap>(page_virtual, 0);
        asi_store<immu_demap>(page_virtual, 0);
        __asm__ volatile("membar #Sync" : : : "memory");

        asi_store<dmmu_tag_access>(tag_access_address, page_virtual);
        asi_store<dmmu_data_access>(index_address, tte);

        asi_store<immu_tag_access>(tag_access_address, page_virtual);
        asi_store<immu_data_access>(index_address, tte);

        __asm__ volatile("membar #Sync" : : : "memory");

        return true;
    }

    namespace {
        [[nodiscard]] [[gnu::always_inline]] inline bool lock_range(
                                      astia::u64 lock_start, astia::u64 lock_end,
                                      astia::u64 protected_start,
                                      astia::u64 protected_end,
                                      astia::u64 load_delta) {
            const astia::u64 page_mask = page_size_8k - 1;

            for (astia::u64 address = lock_start & ~page_mask; address < lock_end;
                 address += page_size_8k) {
                const astia::u64 physical = address - load_delta;

                bool locked = false;

                for (astia::u32 index = 0; index < tlb_entries; ++index) {
                    const slot d =
                        read_slot<dmmu_tag_read, dmmu_data_access>(index);

                    if (!overlaps(d, address, address + page_size_8k))
                        continue;

                    asi_store<dmmu_data_access>(
                        static_cast<astia::u64>(index) << 3, d.tte | tte_lock);

                    locked = true;

                    break;
                }

                if (!locked) {
                    const astia::u32 index =
                        find_replaceable_index(protected_start, protected_end);
                    if (index >= tlb_entries)
                        return false;

                    asi_store<dmmu_tag_access>(tag_access_address, address);
                    asi_store<dmmu_data_access>(
                        static_cast<astia::u64>(index) << 3,
                        make_tte(physical, page_size_8k, page_kind::normal));
                }

                locked = false;

                for (astia::u32 index = 0; index < tlb_entries; ++index) {
                    const slot i =
                        read_slot<immu_tag_read, immu_data_access>(index);

                    if (!overlaps(i, address, address + page_size_8k))
                        continue;

                    asi_store<immu_data_access>(
                        static_cast<astia::u64>(index) << 3, i.tte | tte_lock);

                    locked = true;

                    break;
                }

                if (!locked) {
                    const astia::u32 index =
                        find_replaceable_index(protected_start, protected_end);
                    if (index >= tlb_entries)
                        return false;

                    asi_store<immu_tag_access>(tag_access_address, address);
                    asi_store<immu_data_access>(
                        static_cast<astia::u64>(index) << 3,
                        make_tte(physical, page_size_8k, page_kind::normal));
                }
            }

            __asm__ volatile("membar #Sync" : : : "memory");

            return true;
        }
    } // namespace

    bool lock_kernel_working_set(astia::u64 virtual_start, astia::u64 virtual_end,
                                 astia::u64 load_delta) {
        const astia::u64 text_end   = reinterpret_cast<astia::u64>(__text_end);
        const astia::u64 rodata     = reinterpret_cast<astia::u64>(__rodata_start);
        const astia::u64 data       = reinterpret_cast<astia::u64>(__data_start);
        const astia::u64 data_end   = reinterpret_cast<astia::u64>(__bss_start);

        if (!lock_range(virtual_start, text_end, virtual_start, virtual_end,
                        load_delta))
            return false;

        if (!lock_range(rodata, rodata + page_size_8k, virtual_start,
                        virtual_end, load_delta))
            return false;

        return lock_range(data, data_end, virtual_start, virtual_end,
                          load_delta);
    }

    astia::u64 data_tag(astia::u32 index) {
        if (index >= tlb_entries)
            return 0;

        return asi_load<dmmu_tag_read>(static_cast<astia::u64>(index) << 3);
    }

    astia::u64 instruction_tag(astia::u32 index) {
        if (index >= tlb_entries)
            return 0;

        return asi_load<immu_tag_read>(static_cast<astia::u64>(index) << 3);
    }

    astia::u64 tag_access() {
        return asi_load<dmmu_tag_access>(tag_access_address);
    }

    astia::u64 data_entry(astia::u32 index) {
        if (index >= tlb_entries)
            return 0;

        return asi_load<dmmu_data_access>(static_cast<astia::u64>(index) << 3);
    }
} // namespace astia::arch::sparc64::mmu
