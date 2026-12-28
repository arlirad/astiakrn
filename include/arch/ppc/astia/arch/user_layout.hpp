#pragma once

#include <astia/arch/user_layout_policy.hpp>
#include <astia/common.hpp>
#include <astia/resource_limits.hpp>

// ppc32 user address-space policy (M1, provisional).
//
// e500 is a unified 32-bit effective-address space: there is no higher-half
// split, and isolation between the kernel identity window and user mappings
// comes from TLB translation space / PID, not from address ranges.  This
// policy therefore only reserves non-overlapping windows above the low RAM
// identity window (RAM <= 0x8000000) and below the CCSR device window
// (0xE0000000).  It is what the generic loader/process layout code needs to
// size its fixed arenas; the TLB-side split lands with user mode.
namespace astia::arch::ppc {
    struct user_layout_policy {
        inline static constexpr u32 virtual_address_bits = 32;

        inline static constexpr u64 image_base    = 0x20000000ull;
        inline static constexpr u64 address_limit = 0x80000000ull;
        // Anonymous mappings stop below the fixed TLS arena.  The fixed stack
        // and ring windows remain above the TLS payload.
        inline static constexpr u64 mmap_top  = 0x70000000ull;
        inline static constexpr u64 stack_top = 0x7e000000ull;
        // The per-thread arena grows down from process_tls_first.  A 0x15000
        // stride contains the maximum payload and DSO reserve; the common
        // layout derives the number of slots that fit in the arena.
        inline static constexpr u64 tls_base              = 0x78000000ull;
        inline static constexpr u64 process_tls_first     = 0x67000000ull;
        inline static constexpr u64 process_tls_stride    = 0x00015000ull;
        inline static constexpr u64 ring_base             = 0x7e800000ull;
        inline static constexpr u64 ring_slot_span        = 0x00010000ull;
        inline static constexpr u64 tls_tcb_headroom      = 256;
        inline static constexpr u64 tls_arena_lower_bound = 0x30000000ull;
        inline static constexpr u32 max_ring_slots =
            resource_limits::queue::aio_ring_slots;

        static_assert(stack_top >= 8_mib && stack_top - 8_mib >= image_base);
        static_assert(process_tls_first + 0x15000ull <= tls_base);
        static_assert(process_tls_first - tls_arena_lower_bound >=
                      8192ull * process_tls_stride);
        static_assert(process_tls_first + 0x15000ull <= mmap_top);
        static_assert(ring_base >= process_tls_first + 0x15000ull);
        static_assert(mmap_top + 24ull * 2_mib <= tls_base - 64_kib);

        static constexpr bool is_canonical(u64 address) {
            return address < address_limit;
        }
    };
} // namespace astia::arch::ppc

namespace astia::arch {
    using user_layout_policy = ppc::user_layout_policy;
} // namespace astia::arch
