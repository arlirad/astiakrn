#pragma once

#include <astia/common.hpp>

// ARMv7-A with the short-descriptor MMU has a 32-bit virtual address space.
// The kernel runs identity-mapped in RAM (0x4000_0000 on virt) with the
// device windows just below it (GIC 0x0800_0000, PL011 0x0900_0000, PCIe
// MMIO).  The user range therefore lives in the lowest 128 MiB, clear of
// every kernel identity section, and the address-space port shares
// [kernel_window_base, 4 GiB) into every process map.
namespace astia::arch::armv7 {
    struct user_layout_policy {
        inline static constexpr u32 virtual_address_bits = 32;

        /// First address of the kernel identity window (the GIC on virt).
        /// Everything below it belongs to user space.
        inline static constexpr u64 kernel_window_base = 0x08000000ull;

        inline static constexpr u64 image_base         = 0x00010000ull;
        inline static constexpr u64 address_limit      = kernel_window_base;
        inline static constexpr u64 stack_top          = 0x02000000ull;
        inline static constexpr u64 mmap_top           = 0x04000000ull;
        inline static constexpr u64 process_tls_first  = 0x05000000ull;
        inline static constexpr u64 tls_base           = 0x05800000ull;
        inline static constexpr u64 process_tls_stride = 0x00100000ull;
        inline static constexpr u64 ring_base          = 0x06000000ull;
        inline static constexpr u64 ring_slot_span     = 0x00010000ull;
        inline static constexpr u64 tls_tcb_headroom   = 256;

        /// With a 32-bit address space every representable address is
        /// canonical.
        static constexpr bool is_canonical(u64 address) {
            return address <= 0xffffffffull;
        }
    };
} // namespace astia::arch::armv7
