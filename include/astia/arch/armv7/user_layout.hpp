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
#define ASTIA_ARMV7_KERNEL_WINDOW_BASE 0x83000000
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
#if defined(ASTIA_ARMV7_SUN4I)
        inline static constexpr u64 stack_top             = kernel_window_base / 8;
        inline static constexpr u64 mmap_top              = 0x20000000ull;
        inline static constexpr u64 process_tls_first     = 0x37000000ull;
        inline static constexpr u64 tls_base              = 0x38000000ull;
        inline static constexpr u64 ring_base             = 0x3a000000ull;
        inline static constexpr u64 tls_arena_lower_bound = stack_top;
#else
        inline static constexpr u64 stack_top             = 0x18000000ull;
        inline static constexpr u64 mmap_top              = 0x7b000000ull;
        inline static constexpr u64 process_tls_first     = 0x7a000000ull;
        inline static constexpr u64 tls_base              = 0x7c000000ull;
        inline static constexpr u64 ring_base             = 0x7d000000ull;
        inline static constexpr u64 tls_arena_lower_bound = 0x50000000ull;
        inline static constexpr u64 shared_pcie_base      = 0x30000000ull;
        inline static constexpr u64 shared_pcie_end       = 0x40000000ull;
        inline static constexpr u64 shared_ram_base       = 0x40000000ull;
        inline static constexpr u64 shared_ram_end        = 0x80000000ull;
#endif
        inline static constexpr u64 process_tls_stride = 0x00015000ull;
        inline static constexpr u64 ring_slot_span     = 0x00010000ull;
        inline static constexpr u64 tls_tcb_headroom   = 256;

        /// AIO ring slots the window is spaced for: one directly mapped
        /// slot per ring.
        inline static constexpr u32 max_ring_slots =
            resource_limits::queue::aio_ring_slots;

        static_assert(kernel_window_base != 0 && (kernel_window_base & 0xfffffull) == 0,
                      "the ARMv7 kernel window base is a 1 MiB section slot");
        static_assert(process_tls_stride != 0, "the TLS stride must be nonzero");
#if defined(ASTIA_ARMV7_SUN4I)
        static_assert(image_base < stack_top && stack_top < mmap_top &&
                          mmap_top < process_tls_first && process_tls_first < tls_base &&
                          tls_base < ring_base,
                      "the ARMv7 Sun4i user regions must stay ordered");
#else
        static_assert(image_base < stack_top && stack_top < process_tls_first &&
                          process_tls_first < mmap_top && mmap_top < tls_base &&
                          tls_base < ring_base,
                      "the ARMv7 virt user regions must stay ordered");
#endif

        /// With a 32-bit address space every representable address is
        /// canonical.
        static constexpr bool is_canonical(u64 address) {
            return address <= 0xffffffffull;
        }
    };
} // namespace astia::arch::armv7
