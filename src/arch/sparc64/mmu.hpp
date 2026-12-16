#pragma once

#include <astia/common.hpp>

// Translation Storage Buffer and TLB management for the sun4u bring-up
// port.  The UltraSPARC-IIi MMU is software managed: TLB misses enter the
// handlers in traps.S, which reload entries from the TSB installed here.
namespace astia::arch::sparc64::mmu {
    enum class page_kind : astia::u8 { normal, device };

    struct address_range {
        astia::u64 start;
        astia::u64 end;
    };

    inline constexpr astia::u64 page_size_8k = 0x2000;
    inline constexpr astia::u64 page_size_4m = 0x400000;
    inline constexpr astia::u32 tlb_entries = 64;

    /// Fill the TSB for [virtual_start, virtual_end) plus the TSB itself and
    /// the console, then program the I/D TSB registers.  `load_delta` is
    /// virtual minus physical for the kernel image.  The TSB lives in .data
    /// so it is reachable before the port's own mappings exist.
    bool initialize_tsb(astia::u64 virtual_start, astia::u64 virtual_end,
                        astia::u64 load_delta);

    /// Add one mapping to the TSB (used by the MMU translation proof and by
    /// device discovery).  Returns false when both ways are taken.
    bool tsb_add_mapping(astia::u64 virtual_address, astia::u64 physical_address,
                         page_kind kind);

    /// Primary context the TSB tags are built for (read from the MMU).
    [[nodiscard]] astia::u64 primary_context();

    /// Diagnostic: way-0 tag stored for `virtual_address`.
    [[nodiscard]] astia::u64 tsb_tag_for(astia::u64 virtual_address);

    /// Address of the first TSB entry (it lives in .data).
    [[nodiscard]] astia::u64 tsb_address();

    /// Insert a locked mapping into both MMUs at `index`, demapping the page
    /// first.  The caller must not be executing from or touching `page`.
    bool map(astia::u32 index, astia::u64 virtual_address,
             astia::u64 physical_address, astia::u64 page_size, page_kind kind);

    /// Find a TLB slot whose current entries in both MMUs overlap none of
    /// `ranges`.  Returns tlb_entries when every slot is in use.
    [[nodiscard]] astia::u32 find_replaceable_index(const address_range* ranges,
                                                    astia::u32 count);

    /// Lock every page of `ranges` in both TLBs: an existing entry covering
    /// the page keeps its TTE and gains the lock bit, otherwise a locked 8 KiB
    /// mapping is inserted with physical = virtual - load_delta.  Must run
    /// with interrupts disabled and with the port's trap table active.
    bool lock_pages(const address_range* ranges, astia::u32 count,
                    astia::u64 load_delta);

    /// D-MMU Tag Read register for `index`.
    [[nodiscard]] astia::u64 data_tag(astia::u32 index);

    /// I-MMU Tag Read register for `index`.
    [[nodiscard]] astia::u64 instruction_tag(astia::u32 index);

    /// D-MMU Data Access register for `index`.
    [[nodiscard]] astia::u64 data_entry(astia::u32 index);
} // namespace astia::arch::sparc64::mmu
