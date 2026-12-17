#pragma once

#include <astia/common.hpp>

#include "tlb_pair.hpp"

// 4 KiB TLB entry management for the MIPS64 stage, backed by the shared pair
// allocator.  A MIPS TLB entry covers an even/odd page pair; the software page
// tables decide which halves are valid.
namespace astia::arch::mips64::tlb {
    using entry = astia::arch::mips::tlb_entry;

    /// Number of TLB entries reported by Config1.MMUSize.
    u32 entry_count();

    /// Invalidate every entry (Wired is cleared first).
    void purge_all();

    /// Write one entry at `index`.
    void install(u32 index, const entry& value);

    /// Read back one entry.  Clobbers EntryHi/EntryLo/PageMask.
    entry read(u32 index);

    /// TLB probe for `virtual_address` in `asid`.  On a hit the index is
    /// returned; on a miss Index still has the failure bit set.
    bool probe(u64 virtual_address, u32 asid, u32& index);

    /// Backend the shared pair allocator drives.
    astia::arch::mips::tlb_backend backend();
} // namespace astia::arch::mips64::tlb
