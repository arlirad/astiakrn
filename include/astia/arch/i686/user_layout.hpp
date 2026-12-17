#pragma once

#include <astia/common.hpp>

// 32-bit x86 user address space: the classic 3 GiB user / 1 GiB kernel split.
// Every 32-bit value is a canonical address, so is_canonical only bounds the
// width.  The exact windows are the i386 convention and get refined when the
// ring-3 path lands.

namespace astia::arch::i686 {
    struct user_layout_policy {
        inline static constexpr u32 virtual_address_bits = 32;

        inline static constexpr u64 image_base    = 0x08048000ull;
        inline static constexpr u64 address_limit = 0xC0000000ull;
        // Ordering mirrors x86_64: stack_top < mmap_top < tls_base.  The
        // stack placement hint is checked against mmap_top, so it must not
        // exceed it.
        inline static constexpr u64 stack_top          = 0xBFE00000ull;
        inline static constexpr u64 mmap_top           = 0xBFF00000ull;
        inline static constexpr u64 tls_base           = 0xBFF80000ull;
        inline static constexpr u64 process_tls_first  = 0xBF400000ull;
        inline static constexpr u64 process_tls_stride = 0x00100000ull;
        inline static constexpr u64 ring_base          = 0xB0000000ull;
        inline static constexpr u64 ring_slot_span     = 0x00010000ull;
        inline static constexpr u64 tls_tcb_headroom   = 256;

        static constexpr bool is_canonical(u64 address) {
            return address <= 0xFFFFFFFFull;
        }
    };
} // namespace astia::arch::i686
