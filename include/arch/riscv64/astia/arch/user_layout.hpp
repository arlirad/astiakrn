#pragma once

#include <astia/common.hpp>

// RISC-V 64-bit uses Sv39.  The kernel runs identity-mapped from 0x80200000,
// so the user window is kept below 0x80000000: user mappings and the kernel
// image never share a page.  A later high-half kernel split can widen this.
namespace astia::arch::riscv64 {
    struct user_layout_policy {
        inline static constexpr u32 virtual_address_bits = 39;

        inline static constexpr u64 image_base         = 0x0000000040000000ull;
        inline static constexpr u64 address_limit      = 0x0000000080000000ull;
        inline static constexpr u64 mmap_top           = 0x0000000060000000ull;
        inline static constexpr u64 stack_top          = 0x000000007ff00000ull;
        inline static constexpr u64 tls_base           = 0x0000000078000000ull;
        inline static constexpr u64 process_tls_first  = 0x0000000070000000ull;
        inline static constexpr u64 process_tls_stride = 0x00100000ull;
        inline static constexpr u64 ring_base          = 0x0000000050000000ull;
        inline static constexpr u64 ring_slot_span     = 0x000000010000ull;
        inline static constexpr u64 tls_tcb_headroom   = 256;

        static constexpr bool is_canonical(u64 address) {
            constexpr u64 low_mask = (u64{1} << virtual_address_bits) - 1;
            constexpr u64 sign_bit = u64{1} << (virtual_address_bits - 1);
            const u64     low      = address & low_mask;
            const u64     high     = address & ~low_mask;

            return (high == 0 && (low & sign_bit) == 0) ||
                   (high == ~low_mask && (low & sign_bit) != 0);
        }
    };
} // namespace astia::arch::riscv64

namespace astia::arch {
    using user_layout_policy = riscv64::user_layout_policy;
} // namespace astia::arch
