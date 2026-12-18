#pragma once

#include <astia/arch/user_layout_policy.hpp>
#include <astia/common.hpp>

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
        // The placement ceiling must not sit below the initial stack top:
        // build_user_stack places the stack at a hint just under stack_top
        // through the mmap arena, and place() rejects a hint whose end is
        // above the ceiling.  Live TLS/stack windows are VMA-registered, so
        // placement still avoids them.
        inline static constexpr u64 mmap_top           = 0x7ff00000ull;
        inline static constexpr u64 stack_top          = 0x7ff00000ull;
        inline static constexpr u64 tls_base           = 0x70000000ull;
        inline static constexpr u64 process_tls_first  = 0x68000000ull;
        inline static constexpr u64 process_tls_stride = 0x00100000ull;
        inline static constexpr u64 ring_base          = 0x60000000ull;
        inline static constexpr u64 ring_slot_span     = 0x00010000ull;
        inline static constexpr u64 tls_tcb_headroom   = 256;
        // ppc32 exception frames run on the kernel stack (SPRG3), never on
        // the user stack, and a kernel touch of a lazily grown stack page is
        // a recoverable synchronous TLB miss - so the stack stays
        // demand-paged.
        inline static constexpr bool stack_must_be_resident = false;

        static constexpr bool is_canonical(u64 address) {
            return address < address_limit;
        }
    };
} // namespace astia::arch::ppc

namespace astia::arch {
    using user_layout_policy = ppc::user_layout_policy;
} // namespace astia::arch
