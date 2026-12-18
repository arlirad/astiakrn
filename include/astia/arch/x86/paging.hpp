#pragma once

#include <astia/arch/page_flags.hpp>
#include <astia/common.hpp>

// Paging entry bits shared by the x86 ports.
//
// The low PTE/PDE bits (P, RW, US, PWT, PCD, A, D, PS/PAT, G) are identical in
// 32-bit and 4-level paging; only the entry width, the number of levels and
// the position of the PAT bit on large pages differ, and those stay
// arch-side.  NX is bit 63, so it only exists in a 64-bit entry (x86_64, or
// i686 once PAE + EFER.NXE is on).

namespace astia::arch::x86::paging {
    inline constexpr u32 entry_present       = 1u << 0;
    inline constexpr u32 entry_writable      = 1u << 1;
    inline constexpr u32 entry_user          = 1u << 2;
    inline constexpr u32 entry_write_through = 1u << 3;
    inline constexpr u32 entry_cache_disable = 1u << 4;
    inline constexpr u32 entry_accessed      = 1u << 5;
    inline constexpr u32 entry_dirty         = 1u << 6;
    inline constexpr u32 entry_huge          = 1u << 7;  // PS; PAT on a 4 KiB leaf
    inline constexpr u32 entry_pat           = 1u << 7;  // PAT on a 4 KiB leaf
    inline constexpr u32 entry_pat_2m        = 1u << 12; // PAT on a 2 MiB/1 GiB leaf
    inline constexpr u32 entry_global        = 1u << 8;

    /// NX lives in bit 63 and needs a 64-bit entry plus EFER.NXE.
    inline constexpr u64 entry_no_execute = 1ull << 63;

    /// Frame address masks for the three x86 leaf sizes.
    inline constexpr u64 address_mask_4k = 0x000FFFFFFFFFF000ull;
    inline constexpr u64 address_mask_2m = 0x000FFFFFFFE00000ull;
    inline constexpr u64 address_mask_1g = 0x000FFFFFC0000000ull;

    /// Translate the arch-neutral flags into the common leaf bits.  A mapping
    /// is always present; page_flags::present is a call-site convention, and
    /// page_flags::device has no x86 encoding (no-op).  Callers add the
    /// level-specific bits (huge/PS, PAT position) themselves.
    constexpr u64 leaf_bits(page_flags flags) {
        u64 bits = entry_present;

        if (has_flag(flags, page_flags::writable))
            bits |= entry_writable;

        if (has_flag(flags, page_flags::user))
            bits |= entry_user;

        if (has_flag(flags, page_flags::write_through))
            bits |= entry_write_through;

        if (has_flag(flags, page_flags::cache_disable))
            bits |= entry_cache_disable;

        if (has_flag(flags, page_flags::write_combining))
            bits |= entry_pat;

        if (has_flag(flags, page_flags::global))
            bits |= entry_global;

        if (has_flag(flags, page_flags::no_execute))
            bits |= entry_no_execute;

        return bits;
    }
} // namespace astia::arch::x86::paging
