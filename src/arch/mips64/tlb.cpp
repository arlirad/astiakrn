#include "tlb.hpp"

#include <astia/arch/mips/cp0.hpp>

namespace astia::arch::mips64::tlb {
    namespace {
        using namespace astia::arch::mips::cp0;

        u64 entry_lo(u64 physical, bool valid, bool global, u32 cache) {
            u64 value = ((physical >> 12) << entry_lo_pfn_shift) |
                        (static_cast<u64>(cache) << entry_lo_cache_shift);

            if (valid)
                value |= entry_lo_valid | entry_lo_dirty;

            if (global)
                value |= entry_lo_global;

            return value;
        }
    } // namespace

    u32 entry_count() {
        const u32 config1 = read_config1();

        return ((config1 & config1_mmu_size_mask) >> config1_mmu_size_shift) + 1;
    }

    void purge_all() {
        write_wired(0);
        write_page_mask(page_mask_4k);
        write_entry_hi(0);
        write_entry_lo0(0);
        write_entry_lo1(0);

        const u32 count = entry_count();

        for (u32 index = 0; index < count; ++index) {
            write_index(index);
            tlb_write_indexed();
        }
    }

    void install(u32 index, const entry& value) {
        write_page_mask(value.page_mask);
        write_entry_hi(
            (value.virtual_page & entry_hi_vpn2_mask) |
            ((static_cast<u64>(value.asid) << entry_hi_asid_shift) & entry_hi_asid_mask));
        write_entry_lo0(
            entry_lo(value.even_physical, value.even_valid, value.global, value.cache));
        write_entry_lo1(
            entry_lo(value.odd_physical, value.odd_valid, value.global, value.cache));
        write_index(index);
        tlb_write_indexed();
    }

    entry read(u32 index) {
        write_index(index);
        tlb_read();

        entry value;

        const u64 entry_hi_value = read_entry_hi();

        value.virtual_page = entry_hi_value & entry_hi_vpn2_mask;
        value.asid         = static_cast<u32>((entry_hi_value & entry_hi_asid_mask) >>
                                              entry_hi_asid_shift);

        const u64 even = read_entry_lo0();
        const u64 odd  = read_entry_lo1();

        value.even_physical = ((even & entry_lo_pfn_mask) >> entry_lo_pfn_shift) << 12;
        value.odd_physical  = ((odd & entry_lo_pfn_mask) >> entry_lo_pfn_shift) << 12;
        value.even_valid    = (even & entry_lo_valid) != 0;
        value.odd_valid     = (odd & entry_lo_valid) != 0;

        return value;
    }

    bool probe(u64 virtual_address, u32 asid, u32& index) {
        write_entry_hi(
            (virtual_address & entry_hi_vpn2_mask) |
            ((static_cast<u64>(asid) << entry_hi_asid_shift) & entry_hi_asid_mask));
        tlb_probe();

        index = read_index();

        return (index & index_probe_failure) == 0;
    }

    astia::arch::mips::tlb_backend backend() {
        astia::arch::mips::tlb_backend value;

        value.entry_count = entry_count();
        value.probe       = [](u64 virtual_page, u32 asid, u32& index) {
            return probe(virtual_page, asid, index);
        };
        value.read    = [](u32 index) { return read(index); };
        value.install = [](u32 index, const entry& installed) {
            install(index, installed);
        };

        return value;
    }
} // namespace astia::arch::mips64::tlb
