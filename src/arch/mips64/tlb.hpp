#pragma once

#include <astia/common.hpp>

// 4 KiB TLB entry management for the MIPS64 stage.  A MIPS TLB entry covers an
// even/odd page pair; the software page tables decide which halves are valid.
namespace astia::arch::mips64::tlb {
    struct entry {
        u64  virtual_page  = 0; ///< VPN2, 8 KiB aligned.
        u64  asid          = 0;
        u64  even_physical = 0; ///< Physical base of the even page.
        u64  odd_physical  = 0;
        bool even_valid    = false;
        bool odd_valid     = false;
        u32  cache         = 3; ///< 3 = cached write-back.
        u32  page_mask     = 0; ///< 0 = 4 KiB pages.
    };

    /// Number of TLB entries reported by Config1.MMUSize.
    u32 entry_count();

    /// Invalidate every entry (Wired is cleared first).
    void purge_all();

    /// Write one entry at `index`.
    void install(u32 index, const entry& value);

    /// Read back one entry.  Clobbers EntryHi/EntryLo/PageMask.
    entry read(u32 index);

    /// TLB probe for `virtual_address` in ASID `asid`.  On a hit the index is
    /// returned and `index` receives it; on a miss `index` is the failing
    /// Index value (bit 31 set) and false is returned.
    bool probe(u64 virtual_address, u64 asid, u32& index);
} // namespace astia::arch::mips64::tlb
