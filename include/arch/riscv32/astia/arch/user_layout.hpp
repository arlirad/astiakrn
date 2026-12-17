#pragma once

#include <astia/common.hpp>

// RISC-V 32-bit uses Sv32, a 32-bit virtual address space.  The kernel runs
// identity-mapped from 0x80000000, so the user window is kept below that:
// user mappings and the kernel image never share a top-level (4 MiB) slot.
namespace astia::arch::riscv32 {
    struct user_layout_policy {
        inline static constexpr u32 virtual_address_bits = 32;

        inline static constexpr u64 image_base         = 0x0000000000400000ull;
        inline static constexpr u64 address_limit      = 0x0000000080000000ull;
        inline static constexpr u64 mmap_top           = 0x0000000060000000ull;
        inline static constexpr u64 stack_top          = 0x0000000040000000ull;
        inline static constexpr u64 tls_base           = 0x0000000030000000ull;
        inline static constexpr u64 process_tls_first  = 0x0000000010000000ull;
        inline static constexpr u64 process_tls_stride = 0x00100000ull;
        inline static constexpr u64 ring_base          = 0x0000000070000000ull;
        inline static constexpr u64 ring_slot_span     = 0x0000000000010000ull;
        inline static constexpr u64 tls_tcb_headroom   = 256;

        /// Sv32 is a flat 32-bit space: every value below 2^32 is canonical.
        static constexpr bool is_canonical(u64 address) {
            return (address >> virtual_address_bits) == 0;
        }
    };
} // namespace astia::arch::riscv32

namespace astia::arch {
    using user_layout_policy = riscv32::user_layout_policy;
} // namespace astia::arch
