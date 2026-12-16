#pragma once

#include <astia/common.hpp>

// TLB management for the sun4u bring-up port.  The UltraSPARC-IIi MMU is
// software managed: this module inspects the firmware's entries and inserts
// the port's own locked mappings during bring-up.
namespace astia::arch::sparc64::mmu {
    enum class page_kind : astia::u8 { normal, device };

    struct address_range {
        astia::u64 start;
        astia::u64 end;
    };

    inline constexpr astia::u64 page_size_8k = 0x2000;
    inline constexpr astia::u64 page_size_4m = 0x400000;
    inline constexpr astia::u32 tlb_entries  = 64;

    /// Insert a locked mapping into both MMUs at `index`, demapping the page
    /// first.  The caller must not be executing from or touching `page`.
    bool map(astia::u32 index, astia::u64 virtual_address, astia::u64 physical_address,
             astia::u64 page_size, page_kind kind);

    /// Find a TLB slot whose current entries in both MMUs overlap none of
    /// `ranges`.  Returns tlb_entries when every slot is in use.
    [[nodiscard]] astia::u32 find_replaceable_index(const address_range* ranges,
                                                    astia::u32           count);
} // namespace astia::arch::sparc64::mmu
