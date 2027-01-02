#pragma once

#include <astia/arch/user_layout_policy.hpp>
#include <astia/common.hpp>

// MIPS32 user address layout: USEG, the low 2 GiB (0x0000_0000 ..
// 0x7fff_ffff).  KUSEG is the only user-accessible window on a MIPS32 CPU
// without an MMU identity for KSEG; the kernel lives in KSEG0 above it.
//
// The stack sits near the top of USEG and grows down; the mmap region grows
// up from below it.  The TLS block and the AIO ring live under mmap so a
// large mapping can never collide with the thread pointer.
namespace astia::arch::mips {
#if defined(ASTIA_MIPS_ALLEGREX)
    // PSP (Allegrex, no TLB): every process runs in the same physical window,
    // [0x08800000, 0x0A000000), which the kernel pages in and out on a switch
    // (src/arch/mips/page_map_nommu.cpp). A user address is its own physical
    // address, so the whole layout has to fit in those 24 MiB.
    struct user_layout_policy {
        inline static constexpr u32 virtual_address_bits = 32;

        inline static constexpr u64 image_base            = 0x08800000ull;
        inline static constexpr u64 address_limit         = 0x0a000000ull;
        inline static constexpr u64 mmap_top              = 0x09300000ull;
        inline static constexpr u64 tls_arena_lower_bound = 0x09300000ull;
        inline static constexpr u64 process_tls_first     = 0x09400000ull;
        inline static constexpr u64 process_tls_stride    = 0x00020000ull;
        inline static constexpr u64 tls_base              = 0x09500000ull;
        inline static constexpr u64 ring_base             = 0x09600000ull;
        inline static constexpr u64 ring_slot_span        = 0x00010000ull;
        inline static constexpr u64 stack_top             = 0x09fff000ull;
        inline static constexpr u64 stack_limit_bytes     = 0x00100000ull;
        inline static constexpr u64 tls_tcb_headroom      = 256;

        // Nothing faults on an untouched page here, so a lazily grown
        // stack would silently use whatever the window holds.
        inline static constexpr bool stack_must_be_resident = true;

        static constexpr bool is_canonical(u64 address) {
            return address >= image_base && address < address_limit;
        }
    };
#else
    struct user_layout_policy {
        inline static constexpr u32 virtual_address_bits = 31;

        inline static constexpr u64 image_base         = 0x00400000ull;
        inline static constexpr u64 address_limit      = 0x80000000ull;
        inline static constexpr u64 mmap_top           = 0x70000000ull;
        inline static constexpr u64 stack_top          = 0x7ffff000ull;
        inline static constexpr u64 tls_base           = 0x7f000000ull;
        inline static constexpr u64 process_tls_first  = 0x7e000000ull;
        inline static constexpr u64 process_tls_stride = 0x00100000ull;
        inline static constexpr u64 ring_base          = 0x60000000ull;
        inline static constexpr u64 ring_slot_span     = 0x00010000ull;
        inline static constexpr u64 tls_tcb_headroom   = 256;

        // The user stack stays demand-paged: MIPS exception frames run on
        // the kernel stack, so a kernel touch of a lazily grown stack page
        // is a recoverable synchronous TLB miss.  No stack_must_be_resident
        // flag, so astia::arch::stack_must_be_resident() defaults to false.

        /// USEG has no sign extension: every address below the 2 GiB limit is
        /// canonical.
        static constexpr bool is_canonical(u64 address) {
            return address < address_limit;
        }
    };
#endif
} // namespace astia::arch::mips

namespace astia::arch {
    using user_layout_policy = mips::user_layout_policy;
} // namespace astia::arch
