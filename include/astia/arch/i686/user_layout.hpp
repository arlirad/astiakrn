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
        inline static constexpr u64 stack_top          = 0x80000000ull;
        inline static constexpr u64 mmap_top           = 0xA1000000ull;
        inline static constexpr u64 tls_base           = 0xB0000000ull;
        inline static constexpr u64 process_tls_first  = 0xA0000000ull;
        inline static constexpr u64 process_tls_stride = 0x00015000ull;
        inline static constexpr u64 ring_base          = 0xB8000000ull;
        inline static constexpr u64 ring_slot_span     = 0x00010000ull;
        inline static constexpr u64 tls_tcb_headroom   = 256;
        inline static constexpr u64 tls_arena_lower_bound = stack_top;

        // The ascending order the windows rely on: the main stack hint and
        // the per-thread TLS arena stay below the anonymous ceiling, and the
        // dynamic image range above it must hold several 2 MiB-aligned
        // images.
        static_assert(stack_top <= mmap_top);
        static_assert(process_tls_first <= mmap_top);
        // The main stack (capped at 8 MiB) grows down over the TLS arena's
        // top if the arena is placed too high.
        static_assert(process_tls_first + (8 * 1024 * 1024) <= stack_top);
        static_assert(mmap_top < tls_base);
        static_assert(tls_base - mmap_top >= 8 * 1024 * 1024);

        static constexpr bool is_canonical(u64 address) {
            return address <= 0xFFFFFFFFull;
        }
    };
} // namespace astia::arch::i686
