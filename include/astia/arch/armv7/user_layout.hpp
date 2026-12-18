#pragma once

#include <astia/common.hpp>
#include <astia/resource_limits.hpp>

// ARMv7-A with the short-descriptor MMU has a 32-bit virtual address space.
// The kernel runs identity-mapped in RAM with the device windows below it,
// and the address-space port shares [kernel_window_base, 4 GiB) into every
// process map.  Everything below the window belongs to user space.
//
// A platform whose devices sit lower than virt's GIC lowers the window at
// build time through ASTIA_ARMV7_KERNEL_WINDOW_BASE.  It must stay at or below
// the lowest device address the platform maps: a device below the window is
// dropped from process maps.  The 0x0800_0000 default keeps the QEMU virt
// layout (GIC at 0x0800_0000); the Allwinner A10 sets 0x0100_0000 for its
// peripherals at 0x01c0_0000 (INTC, UART, PIT).
#if !defined(ASTIA_ARMV7_KERNEL_WINDOW_BASE)
#define ASTIA_ARMV7_KERNEL_WINDOW_BASE 0x08000000
#endif

namespace astia::arch::armv7 {
    struct user_layout_policy {
        inline static constexpr u32 virtual_address_bits = 32;

        /// First address of the kernel identity window.  Must be 1 MiB
        /// aligned (a level-1 section slot) and at or below the platform's
        /// lowest mapped device address.
        inline static constexpr u64 kernel_window_base =
            static_cast<u64>(ASTIA_ARMV7_KERNEL_WINDOW_BASE);

        inline static constexpr u64 image_base    = 0x00010000ull;
        inline static constexpr u64 address_limit = kernel_window_base;

        /// The user regions are fractions of the window, so they stay
        /// ordered and inside address_limit when a platform lowers it.  At
        /// the 0x0800_0000 default they reproduce the original fixed layout
        /// (stack 0x0200_0000, mmap 0x0400_0000, TLS 0x0500_0000/0x0580_0000,
        /// rings 0x0600_0000).
        inline static constexpr u64 stack_top          = kernel_window_base / 4;
        inline static constexpr u64 mmap_top           = kernel_window_base / 2;
        inline static constexpr u64 process_tls_first  = kernel_window_base * 5 / 8;
        inline static constexpr u64 tls_base           = kernel_window_base * 11 / 16;
        inline static constexpr u64 process_tls_stride = kernel_window_base / 128;
        inline static constexpr u64 ring_base          = kernel_window_base * 3 / 4;
        inline static constexpr u64 ring_slot_span     = 0x00010000ull;
        inline static constexpr u64 tls_tcb_headroom   = 256;

        /// AIO ring slots the window is spaced for: one directly mapped
        /// slot per ring.
        inline static constexpr u32 max_ring_slots =
            resource_limits::queue::aio_ring_slots;

        static_assert(kernel_window_base != 0 && (kernel_window_base & 0xfffffull) == 0,
                      "the ARMv7 kernel window base is a 1 MiB section slot");
        static_assert(process_tls_stride != 0, "the TLS stride must be nonzero");
        static_assert(image_base < stack_top && stack_top < mmap_top &&
                          mmap_top < process_tls_first && process_tls_first < tls_base &&
                          tls_base < ring_base,
                      "the ARMv7 user regions must stay ordered");
        // The rings are mapped directly, one slot per ring at
        // ring_base + index * ring_slot_span, so the whole window must stay
        // below the kernel identity window.  On the Allwinner A10 (16 MiB
        // window) it ends exactly at kernel_window_base; the QEMU virt
        // default leaves slack.  A slot-count or span change that crossed
        // the boundary would let a ring mapping overwrite kernel memory.
        static_assert(ring_base + static_cast<u64>(max_ring_slots) * ring_slot_span <=
                          kernel_window_base,
                      "the AIO ring window must not overlap the kernel window");

        /// With a 32-bit address space every representable address is
        /// canonical.
        static constexpr bool is_canonical(u64 address) {
            return address <= 0xffffffffull;
        }
    };
} // namespace astia::arch::armv7
