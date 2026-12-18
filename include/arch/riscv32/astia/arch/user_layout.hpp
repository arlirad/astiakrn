#pragma once

#include <astia/arch/user_layout_policy.hpp>
#include <astia/common.hpp>

// RISC-V 32-bit uses Sv32, a 32-bit virtual address space.  The kernel runs
// identity-mapped from 0x80000000, so the user window is kept below that:
// user mappings and the kernel image never share a top-level (4 MiB) slot.
//
// The `virt` machine puts device MMIO *inside* the user window (CLINT at
// 0x02000000, PLIC at 0x0c000000, UART at 0x10000000, virtio-mmio at
// 0x10001000), so every user window below must stay clear of
// [0x00100000, 0x10010000).  The windows ascend:
//
//   image_base < stack < process TLS arena < mmap < dynamic images < TLS
//   payload < AIO ring < address_limit
//
// `mmap_top` is the placement ceiling for anonymous mappings; the dynamic
// image allocator owns [mmap_top, tls_base).  The process TLS arena sits below
// the PCIe ECAM window so a mapped ECAM can never collide with a TLS slot, and
// every user window stays below the PCIe MMIO32 window at 0x40000000.
namespace astia::arch::riscv32 {
    struct user_layout_policy {
        inline static constexpr u32 virtual_address_bits = 32;

        inline static constexpr u64 image_base    = 0x0000000000400000ull;
        inline static constexpr u64 address_limit = 0x0000000080000000ull;

        /// Main-thread stack top; the stack grows down from here.
        inline static constexpr u64 stack_top = 0x0000000030000000ull;

        /// Per-thread TLS slots allocate downwards from here, one
        /// `process_tls_stride` apart: the arena below is above the stack and
        /// the arena above stops before `mmap_top`.
        inline static constexpr u64 process_tls_first  = 0x000000002f400000ull;
        inline static constexpr u64 process_tls_stride = 0x00100000ull;

        /// Anonymous-mapping ceiling, and the floor of the dynamic-image
        /// range [mmap_top, tls_base).
        inline static constexpr u64 mmap_top = 0x0000000034000000ull;
        inline static constexpr u64 tls_base = 0x0000000038000000ull;

        /// Kernel-only PCIe windows: configuration space (only bus 0 is
        /// mapped) and the 32-bit MMIO window.  No user mapping may cover
        /// them, fixed or placed.
        inline static constexpr u64 pci_ecam_base  = 0x0000000030000000ull;
        inline static constexpr u64 pci_ecam_bytes = 0x0000000000100000ull;
        inline static constexpr u64 pci_mmio_base  = 0x0000000040000000ull;
        inline static constexpr u64 pci_mmio_bytes = 0x0000000040000000ull;

        /// Lowest address anonymous mappings may take.  It sits above the
        /// whole per-thread TLS arena (nominal slots and the worst-case
        /// walk), so mmap pressure can never consume the TLS slots.
        inline static constexpr u64 mmap_floor = 0x0000000030100000ull;

        /// AIO ring window; one slot is `ring_slot_span` apart.
        inline static constexpr u64 ring_base      = 0x000000003c000000ull;
        inline static constexpr u64 ring_slot_span = 0x0000000000010000ull;

        inline static constexpr u64 tls_tcb_headroom = 256;

        /// Sv32 is a flat 32-bit space: every value below 2^32 is canonical.
        static constexpr bool is_canonical(u64 address) {
            return (address >> virtual_address_bits) == 0;
        }
    };
} // namespace astia::arch::riscv32

namespace astia::arch {
    using user_layout_policy = riscv32::user_layout_policy;
} // namespace astia::arch
