#pragma once

#include <astia/common.hpp>

// 32-bit two-level paging for the early stage: one page directory of 4 MiB
// pages (PSE) identity-mapping the low physical memory the stage runs in.
// The kernel proper replaces this with the shared page_map once the generic
// graph comes up; this is the minimal "paging on" proof.

namespace astia::arch::i686::paging {
    /// Identity-map [0, limit) with 4 MiB pages, load CR3, set CR4.PSE and
    /// enable CR0.PG|WP.  Returns false when limit is zero.
    bool enable_identity(u64 limit);

    /// Number of bytes identity-mapped by the last enable_identity().
    u64 mapped_bytes();

    u32 read_cr0();

    /// Turn on CR0.PG|WP for the page map already in CR3.  The generic entry
    /// path starts with paging off, so the paging init step calls this once
    /// its kernel map is installed.
    void enable();

    u32 read_cr3();
} // namespace astia::arch::i686::paging
