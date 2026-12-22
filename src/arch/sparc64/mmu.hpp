#pragma once

#include <astia/common.hpp>

// TSB and TLB management for the sun4u bring-up port.  The UltraSPARC-IIi MMU
// is software managed: TLB misses enter the handlers in traps.S, which reload
// entries from the TSB installed here.
namespace astia::arch::sparc64::mmu {
    enum class page_kind : astia::u8 { normal, device };

    struct address_range {
        astia::u64 start;
        astia::u64 end;
    };

    inline constexpr astia::u64 page_size_8k = 0x2000;
    inline constexpr astia::u64 page_size_4m = 0x400000;
    inline constexpr astia::u32 tlb_entries  = 64;

    /// Fill the TSB for [virtual_start, virtual_end) plus the TSB itself.
    /// `load_delta` is virtual minus physical for the kernel image.  The TSB
    /// lives in .data so it is reachable before the port's own mappings
    /// exist.  The MMU keeps using the firmware TSB until activate_tsb().
    bool prepare_tsb(astia::u64 virtual_start, astia::u64 virtual_end,
                     astia::u64 load_delta);

    /// Value to program into the I/D TSB registers (base plus size field).
    [[nodiscard]] astia::u64 tsb_register_value();

    /// Add one mapping to the TSB (used by the MMU translation proof and by
    /// device discovery).  `load_delta` is virtual minus physical for the
    /// kernel image; the TSB is written through the physical-bypass ASI so
    /// filling it never depends on its own mappings.  User mappings go to
    /// way 0, kernel mappings to the pinned way 1, so a user address space
    /// can never displace a kernel entry.  Returns false when the mapping's
    /// way is taken by a different tag.
    bool tsb_add_mapping(astia::u64 virtual_address, astia::u64 physical_address,
                         page_kind kind, astia::u64 load_delta, bool user = false);

    /// Remove the TSB entries holding `virtual_address` and demap the page
    /// from the I/D TLBs.  Slots with another tag are left alone even when
    /// they share the index.  `load_delta` is virtual minus physical for the
    /// image.
    void tsb_remove_mapping(astia::u64 virtual_address, astia::u64 load_delta);

    /// Demap one page from both TLBs (no TSB change).
    void demap(astia::u64 virtual_address);

    /// Raw I/D TSB register values, for saving and restoring firmware state.
    [[nodiscard]] astia::u64 read_tsb_register(bool instruction);
    void                     write_tsb_register(bool instruction, astia::u64 value);

    /// Address of the first TSB entry (it lives in .data).
    [[nodiscard]] astia::u64 tsb_address();

    /// Insert a locked mapping into both MMUs at `index`, demapping the page
    /// first.  The caller must not be executing from or touching `page`.
    bool map(astia::u32 index, astia::u64 virtual_address, astia::u64 physical_address,
             astia::u64 page_size, page_kind kind);

    /// Find a TLB slot whose current entries in both MMUs overlap none of
    /// `ranges`.  Returns tlb_entries when every slot is in use.
    [[nodiscard]] astia::u32 find_replaceable_index(const address_range* ranges,
                                                    astia::u32           count);

    /// Lock [start, end) in both MMUs: an existing entry covering a page keeps
    /// its tag and TTE and gains the lock bit, otherwise a locked 8 KiB
    /// mapping is inserted with physical = virtual - load_delta.  `protected`
    /// is the range whose entries must not be replaced (the kernel image).
    bool lock_region(astia::u64 start, astia::u64 end, astia::u64 load_delta,
                     address_range protected_range);
} // namespace astia::arch::sparc64::mmu
