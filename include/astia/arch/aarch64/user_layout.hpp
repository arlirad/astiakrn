#pragma once

#include <astia/common.hpp>

// AArch64 keeps the same 48-bit lower-half user address space as the x86_64
// port.  TCR_EL1.T0SZ = 16 makes TTBR0 translate VA [0, 2^48); the generic
// process, loader, TLS, and AIO-ring layout is therefore shared unchanged.
namespace astia::arch::aarch64 {
    struct user_layout_policy {
        inline static constexpr u32 virtual_address_bits = 48;

        // Above the identity-mapped kernel image (0x4040_0000 on virt) so a
        // static userspace BSS cannot land on kernel pages.
        inline static constexpr u64 image_base            = 0x0000000050000000ull;
        inline static constexpr u64 address_limit         = 0x0000800000000000ull;
        inline static constexpr u64 mmap_top              = 0x00007fffe0000000ull;
        inline static constexpr u64 stack_top             = 0x00007ffffff000ull;
        inline static constexpr u64 tls_base              = 0x00007ffff0000000ull;
        inline static constexpr u64 process_tls_first     = 0x00007fffef000000ull;
        inline static constexpr u64 process_tls_stride    = 0x00100000ull;
        inline static constexpr u64 ring_base             = 0x0000700000000000ull;
        inline static constexpr u64 ring_slot_span        = 0x000000010000ull;
        inline static constexpr u64 tls_tcb_headroom      = 256;
        inline static constexpr u64 tls_arena_lower_bound = stack_top;

        // Exception entry switches to the kernel stack, so user stack pages
        // can stay demand-paged and grow through a repaired write fault.
        inline static constexpr bool stack_must_be_resident = false;

        static constexpr bool is_canonical(u64 address) {
            constexpr u64 low_mask = (u64{1} << virtual_address_bits) - 1;
            constexpr u64 sign_bit = u64{1} << (virtual_address_bits - 1);
            const u64     low      = address & low_mask;
            const u64     high     = address & ~low_mask;

            return (high == 0 && (low & sign_bit) == 0) ||
                   (high == ~low_mask && (low & sign_bit) != 0);
        }
    };
} // namespace astia::arch::aarch64
