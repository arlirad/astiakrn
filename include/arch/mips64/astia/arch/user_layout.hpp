#pragma once

#include <astia/common.hpp>

// MIPS64 user address layout: USEG, the low 2 GiB (0x0000_0000 ..
// 0x7fff_ffff).  With Status.UX=0 user mode is limited to this 32-bit window,
// and the kernel lives in KSEG0 above it, so the same layout as the 32-bit
// MIPS port applies.  A later 64-bit user address space (UX=1) would widen
// address_limit and move the regions.
//
// The stack sits near the top of USEG and grows down; the mmap region grows
// up from below it.  The TLS block and the AIO ring live under mmap so a
// large mapping can never collide with the thread pointer.
namespace astia::arch::mips64 {
    struct user_layout_policy {
        inline static constexpr u32 virtual_address_bits = 31;

        inline static constexpr u64 image_base    = 0x00400000ull;
        inline static constexpr u64 address_limit = 0x80000000ull;
        // Everything stays below USEG 0x40000000: KSEG2 [0xc0000000,
        // 0xe0000000) aliases USEG [0x40000000, 0x60000000) through the shared
        // VA[30:12] page-table index, and kernel heap entries are global, so
        // no user mapping may land in that window.  Half of USEG is plenty.
        inline static constexpr u64 mmap_top           = 0x3ff00000ull;
        inline static constexpr u64 stack_top          = 0x3ff00000ull;
        inline static constexpr u64 tls_base           = 0x37000000ull;
        inline static constexpr u64 process_tls_first  = 0x36000000ull;
        inline static constexpr u64 process_tls_stride = 0x00100000ull;
        inline static constexpr u64 ring_base          = 0x30000000ull;
        inline static constexpr u64 ring_slot_span     = 0x00010000ull;
        inline static constexpr u64 tls_tcb_headroom   = 256;

        /// USEG has no sign extension: every address below the 2 GiB limit is
        /// canonical.
        static constexpr bool is_canonical(u64 address) {
            return address < address_limit;
        }
    };
} // namespace astia::arch::mips64

namespace astia::arch {
    using user_layout_policy = mips64::user_layout_policy;
} // namespace astia::arch
