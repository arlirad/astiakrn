#pragma once

#include <astia/common.hpp>

// RISC-V 64-bit uses Sv39.  The kernel runs identity-mapped in the low half
// (slots 0..255), so user space lives in the canonical high half (slots
// 256..511); page_map::create shares the low half with child address spaces
// and leaves the user half private.
//
// The user windows ascend:
//
//   image_base < process TLS slots < mmap < dynamic images < TLS payload
//   < stack < AIO ring < address_limit
//
// `mmap_top` is the placement ceiling for anonymous mappings and the floor of
// the dynamic-image window [mmap_top, tls_base) that src/dl/dl.cpp hands to
// its allocator - the two must not be inverted or every PT_INTERP exec fails
// with ENOEXEC (astiakrn#1274).
namespace astia::arch::riscv64 {
    struct user_layout_policy {
        inline static constexpr u32 virtual_address_bits = 39;

        inline static constexpr u64 image_base            = 0xFFFFFFC000000000ull;
        inline static constexpr u64 address_limit         = 0xFFFFFFC080000000ull;
        inline static constexpr u64 mmap_top              = 0xFFFFFFC030000000ull;
        inline static constexpr u64 stack_top             = 0xFFFFFFC060000000ull;
        inline static constexpr u64 tls_base              = 0xFFFFFFC040000000ull;
        inline static constexpr u64 process_tls_first     = 0xFFFFFFC020000000ull;
        inline static constexpr u64 process_tls_stride    = 0x00015000ull;
        inline static constexpr u64 ring_base             = 0xFFFFFFC070000000ull;
        inline static constexpr u64 ring_slot_span        = 0x000000010000ull;
        inline static constexpr u64 tls_tcb_headroom      = 256;
        inline static constexpr u64 tls_arena_lower_bound = image_base;

        static constexpr bool is_canonical(u64 address) {
            constexpr u64 low_mask = (u64{1} << virtual_address_bits) - 1;
            constexpr u64 sign_bit = u64{1} << (virtual_address_bits - 1);
            const u64     low      = address & low_mask;
            const u64     high     = address & ~low_mask;

            return (high == 0 && (low & sign_bit) == 0) ||
                   (high == ~low_mask && (low & sign_bit) != 0);
        }
    };

    static_assert(user_layout_policy::process_tls_first < user_layout_policy::mmap_top,
                  "the process TLS slots must stay below the mmap ceiling");
    static_assert(user_layout_policy::mmap_top < user_layout_policy::tls_base,
                  "the dynamic-image window [mmap_top, tls_base) is empty");
    static_assert(user_layout_policy::tls_base < user_layout_policy::stack_top,
                  "the TLS payload must stay below the main stack");
    static_assert(user_layout_policy::stack_top < user_layout_policy::ring_base,
                  "the main stack must stay below the AIO ring");
    static_assert(user_layout_policy::ring_base < user_layout_policy::address_limit,
                  "the AIO ring must stay below the address limit");
} // namespace astia::arch::riscv64

namespace astia::arch {
    using user_layout_policy = riscv64::user_layout_policy;
} // namespace astia::arch
