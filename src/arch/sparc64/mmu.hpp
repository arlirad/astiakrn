#pragma once

#include <astia/common.hpp>

// Direct TLB management for the sun4u bring-up port.  The UltraSPARC-IIi MMU
// is software managed: entries are written through the MMU ASIs, and a
// software TSB serves TLB misses.  The bring-up stage installs explicit
// locked entries; TSB miss handling is the next stage.
namespace astia::arch::sparc64::mmu {
    enum class page_kind : astia::u8 { normal, device };

    inline constexpr astia::u64 page_size_8k = 0x2000;
    inline constexpr astia::u64 page_size_4m = 0x400000;
    inline constexpr astia::u32 tlb_entries = 64;

    /// Insert a locked mapping into both the D- and I-MMU at `index`.  The
    /// page is demapped first, so the caller must not be executing from or
    /// touching it when this runs.  The virtual and physical page offsets
    /// must agree.
    bool map(astia::u32 index, astia::u64 virtual_address,
             astia::u64 physical_address, astia::u64 page_size, page_kind kind);

    /// Lock the pages the bring-up stage executes or touches: kernel text
    /// (including the trap table and entry stacks), the real rodata page and
    /// the data pages up to bss.  The module-symbol table and bss are not
    /// locked: they are not touched before a TSB miss path exists.  Entries
    /// mapping anything in [virtual_start, virtual_end) are never replaced.
    /// Must run with interrupts disabled.
    bool lock_kernel_working_set(astia::u64 virtual_start, astia::u64 virtual_end,
                                 astia::u64 load_delta);

    /// Pick a TLB index whose current D- and I-MMU tags do not map anything
    /// in [protected_start, protected_end).  Returns tlb_entries when every
    /// slot is in use by that range.
    [[nodiscard]] astia::u32 find_replaceable_index(astia::u64 protected_start,
                                                    astia::u64 protected_end);

    /// Tag stored in the D-MMU for `index` (read back through the Tag Read
    /// register), or 0 when `index` is out of range.
    [[nodiscard]] astia::u64 data_tag(astia::u32 index);

    /// Tag stored in the I-MMU for `index`.
    [[nodiscard]] astia::u64 instruction_tag(astia::u32 index);

    /// Data stored in the D-MMU for `index`.
    [[nodiscard]] astia::u64 data_entry(astia::u32 index);

    /// Current D-MMU Tag Access register value (diagnostics).
    [[nodiscard]] astia::u64 tag_access();
} // namespace astia::arch::sparc64::mmu
