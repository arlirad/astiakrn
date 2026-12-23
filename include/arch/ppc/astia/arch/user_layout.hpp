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
        // The windows ascend: process TLS slots < mmap arena ceiling = dl
        // window start < dynamic images < TLS payload < stack < AIO ring <
        // address limit.  The stack is mapped MAP_FIXED at
        // [stack_top - user_stack_bytes, stack_top), so what matters is that
        // it stays clear of the dl window - asserted in
        // astia::proc::user_layout - not that mmap_top covers stack_top
        // (astiakrn#1297).
        inline static constexpr u64 mmap_top           = 0x70000000ull;
        inline static constexpr u64 stack_top          = 0x7e000000ull;
        inline static constexpr u64 tls_base           = 0x78000000ull;
        inline static constexpr u64 process_tls_first  = 0x68000000ull;
        inline static constexpr u64 process_tls_stride = 0x00100000ull;
        inline static constexpr u64 ring_base          = 0x7e800000ull;
        inline static constexpr u64 ring_slot_span     = 0x00010000ull;
        inline static constexpr u64 tls_tcb_headroom   = 256;
        // ppc32 exception frames run on the kernel stack (SPRG3), never on
        // the user stack, and a kernel touch of a lazily grown stack page is
        // a recoverable synchronous TLB miss - so the stack stays
        // demand-paged.
        inline static constexpr bool stack_must_be_resident = false;

        /// AIO ring slots the window is spaced for: one directly mapped slot
        /// per ring.
        inline static constexpr u32 max_ring_slots =
            resource_limits::queue::aio_ring_slots;

        static_assert(mmap_top < tls_base && tls_base < stack_top &&
                          stack_top <= ring_base,
                      "the ppc user windows must ascend: dl window, TLS payload, "
                      "stack, AIO ring");
        // The rings are mapped directly at ring_base + index * ring_slot_span,
        // so the whole window - not one slot - must stay inside the space.
        static_assert(ring_base + static_cast<u64>(max_ring_slots) * ring_slot_span <=
                          address_limit,
                      "the AIO ring window must stay inside the user address space");
        // Per-thread TLS slots are placed upward from process_tls_first; the
        // arena must end below mmap_top so no slot can land in the
        // dynamic-image window [mmap_top, tls_base).
        static_assert(
            process_tls_first +
                    static_cast<u64>(resource_limits::policy::threads_per_process) *
                        process_tls_stride <=
                mmap_top,
            "the process TLS slots must stay below the dynamic-image window");

        static constexpr bool is_canonical(u64 address) {
            return address < address_limit;
        }
    };
} // namespace astia::arch::ppc

namespace astia::arch {
    using user_layout_policy = ppc::user_layout_policy;
} // namespace astia::arch
