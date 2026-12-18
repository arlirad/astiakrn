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
        // Ascending: per-thread TLS arena < main stack < mmap < dynamic
        // images < TLS payload < address limit.  The per-thread TLS slots
        // allocate downwards from process_tls_first, and the main stack grows
        // down from stack_top, so the two must not meet.  The stack placement
        // hint is checked against mmap_top, so it must not exceed it, and
        // process_tls_first must stay below mmap_top so TLS slots never enter
        // the dynamic image range [mmap_top, tls_base).  That range must hold
        // whole dynamic images aligned to 2 MiB (dl's allocator), so it is
        // tens of MiB, not the few hundred KiB the original numbers left.
        inline static constexpr u64 stack_top          = 0xBBE00000ull;
        inline static constexpr u64 process_tls_first  = 0xBB500000ull;
        inline static constexpr u64 process_tls_stride = 0x00100000ull;
        inline static constexpr u64 mmap_top           = 0xBBF80000ull;
        inline static constexpr u64 tls_base           = 0xBFF80000ull;
        inline static constexpr u64 ring_base          = 0xB0000000ull;
        inline static constexpr u64 ring_slot_span     = 0x00010000ull;
        inline static constexpr u64 tls_tcb_headroom   = 256;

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
