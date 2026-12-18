#pragma once

#include <astia/common.hpp>

// SPARC V9 user address space for the sun4u port.  The kernel image lives
// just above 0x4000_0000, so user mappings start well above it; the rest of
// the policy matches the other 64-bit ports (48-bit canonical addresses).
namespace astia::arch::sparc64 {
    struct user_layout_policy {
        inline static constexpr u32 virtual_address_bits = 48;

        // Above the sun4u kernel image (0x4000_4000 plus the loaded size) so a
        // static userspace BSS cannot land on kernel pages.
        inline static constexpr u64 image_base         = 0x0000000078000000ull;
        inline static constexpr u64 address_limit      = 0x0000800000000000ull;
        inline static constexpr u64 mmap_top           = 0x00007fffe0000000ull;
        inline static constexpr u64 stack_top          = 0x00007fffffe000ull;
        inline static constexpr u64 tls_base           = 0x00007ffff0000000ull;
        inline static constexpr u64 process_tls_first  = 0x00007fffef000000ull;
        inline static constexpr u64 process_tls_stride = 0x00100000ull;
        inline static constexpr u64 ring_base          = 0x000070000c000000ull;
        inline static constexpr u64 ring_slot_span     = 0x000000010000ull;
        inline static constexpr u64 tls_tcb_headroom   = 256;

        // A window spill runs in the kernel with traps disabled and writes the
        // user's %sp, so it cannot take a page fault on a lazily absent stack
        // page.  The user stack is the spill area and must be resident before
        // the thread runs (same hazard as the SPARC V8 port).
        inline static constexpr bool stack_must_be_resident = true;

        static constexpr bool is_canonical(u64 address) {
            constexpr u64 low_mask = (u64{1} << virtual_address_bits) - 1;
            constexpr u64 sign_bit = u64{1} << (virtual_address_bits - 1);
            const u64     low      = address & low_mask;
            const u64     high     = address & ~low_mask;

            return (high == 0 && (low & sign_bit) == 0) ||
                   (high == ~low_mask && (low & sign_bit) != 0);
        }
    };
} // namespace astia::arch::sparc64
