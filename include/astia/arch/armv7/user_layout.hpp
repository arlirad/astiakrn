#pragma once

#include <astia/common.hpp>
#include <astia/resource_limits.hpp>

// ARMv7-A with the short-descriptor MMU has a 32-bit virtual address space.
// The kernel runs identity-mapped in RAM with the device windows below it,
// and the address-space port shares [kernel_window_base, 4 GiB) into every
// process map. Everything below the window belongs to user space.
//
// A platform whose devices sit lower than virt's GIC lowers the window at
// build time through ASTIA_ARMV7_KERNEL_WINDOW_BASE. Platform overrides must
// leave enough user address space for the default TLS slot count.
#if !defined(ASTIA_ARMV7_KERNEL_WINDOW_BASE)
#define ASTIA_ARMV7_KERNEL_WINDOW_BASE 0x08000000
#endif

namespace astia::arch::armv7 {
    struct user_layout_policy {
        inline static constexpr u32 virtual_address_bits = 32;

        /// First address of the kernel identity window. Must be 1 MiB aligned.
        inline static constexpr u64 kernel_window_base =
            static_cast<u64>(ASTIA_ARMV7_KERNEL_WINDOW_BASE);

        inline static constexpr u64 image_base    = 0x00010000ull;
        inline static constexpr u64 address_limit = kernel_window_base;

        /// The user regions are fractions of the window, so they stay
        /// ordered and inside address_limit when a platform lowers it. The
        /// process TLS stride is the minimum geometry; cloned mappings use
        /// their actual rounded size.
        inline static constexpr u64 stack_top             = kernel_window_base / 8;
        inline static constexpr u64 process_tls_first     = kernel_window_base / 2;
        inline static constexpr u64 mmap_top              = kernel_window_base * 5 / 8;
        inline static constexpr u64 tls_base              = kernel_window_base * 11 / 16;
        inline static constexpr u64 ring_base             = kernel_window_base * 3 / 4;
        inline static constexpr u64 tls_arena_lower_bound = stack_top;
        inline static constexpr u64 shared_pcie_base      = 0x30000000ull;
        inline static constexpr u64 shared_pcie_end       = 0x40000000ull;
        inline static constexpr u64 shared_ram_base       = 0x40000000ull;
        inline static constexpr u64 shared_ram_end        = 0x80000000ull;
        inline static constexpr u64 process_tls_stride    = 0x00015000ull;
        inline static constexpr u64 ring_slot_span        = 0x00010000ull;
        inline static constexpr u64 tls_tcb_headroom      = 256;

        /// AIO ring slots the window is spaced for: one directly mapped
        /// slot per ring.
        inline static constexpr u32 max_ring_slots =
            resource_limits::queue::aio_ring_slots;

        static_assert(kernel_window_base != 0 && (kernel_window_base & 0xfffffull) == 0,
                      "the ARMv7 kernel window base is a 1 MiB section slot");
        static_assert(process_tls_stride != 0, "the TLS stride must be nonzero");
        static_assert(image_base < stack_top && stack_top < process_tls_first &&
                          process_tls_first < mmap_top && mmap_top < tls_base &&
                          tls_base < ring_base,
                      "the ARMv7 user regions must stay ordered");
        static_assert(ring_base + static_cast<u64>(max_ring_slots) * ring_slot_span <=
                          address_limit,
                      "the AIO ring window must not overlap the kernel window");

        /// With a 32-bit address space every representable address is
        /// canonical.
        static constexpr bool is_canonical(u64 address) {
            return address <= 0xffffffffull;
        }
    };
} // namespace astia::arch::armv7
