#pragma once

#include <astia/common.hpp>

// Fixed MMIO layout of the QEMU RISC-V `virt` machine that the arch and boot
// layers share (the platform board header carries the rest).
namespace astia::arch::riscv64::virt_layout {
    constexpr u64 pci_ecam_base = 0x30000000;
    constexpr u64 pci_ecam_size = 0x10000000;
    constexpr u64 pci_mmio_base = 0x40000000;
    constexpr u64 pci_mmio_size = 0x40000000;
} // namespace astia::arch::riscv64::virt_layout
