#pragma once

#include <astia/common.hpp>

// ARMv7-A with the short-descriptor MMU has a 32-bit virtual address space.
// The kernel runs identity-mapped in RAM (0x4000_0000 on virt) and shares the
// space with the user image, so the regions below are kept clear of the
// kernel window; the final split is settled with the address-space port.
namespace astia::arch::armv7 {
    struct user_layout_policy {
        inline static constexpr u32 virtual_address_bits = 32;

        inline static constexpr u64 image_base         = 0x00010000ull;
        inline static constexpr u64 address_limit      = 0x100000000ull;
        inline static constexpr u64 mmap_top           = 0x10000000ull;
        inline static constexpr u64 stack_top          = 0x20000000ull;
        inline static constexpr u64 tls_base           = 0x30000000ull;
        inline static constexpr u64 process_tls_first  = 0x2e000000ull;
        inline static constexpr u64 process_tls_stride = 0x00100000ull;
        inline static constexpr u64 ring_base          = 0x30000000ull;
        inline static constexpr u64 ring_slot_span     = 0x00010000ull;
        inline static constexpr u64 tls_tcb_headroom   = 256;

        /// With a 32-bit address space every representable address is
        /// canonical.
        static constexpr bool is_canonical(u64 address) {
            return address <= 0xffffffffull;
        }
    };
} // namespace astia::arch::armv7
