#pragma once

#include <astia/common.hpp>

// Fixed addresses of the QEMU `virt` RISC-V 32-bit machine before the DTB has
// been parsed.  The stage re-resolves the console and interrupt controller
// from the device tree once it is validated; these constants only make the
// first diagnostic possible.  They are 32-bit because RV32 has no wider
// physical address.
namespace astia::plat::riscv32_virt {
    constexpr u32 ram_base   = 0x80000000;
    constexpr u32 ram_window = 0x80000000;

    constexpr u32 uart_base  = 0x10000000;
    constexpr u32 uart_size  = 0x100;
    constexpr u32 uart_clock = 3686400;

    constexpr u32 plic_base = 0x0c000000;
    constexpr u32 plic_size = 0x600000;

    constexpr u32 clint_base = 0x02000000;

    // PCIe ECAM window (QEMU virt).  Only bus 0 is mapped for now: one 4 KiB
    // config page per function, 1 MiB per bus.
    constexpr u32 ecam_base      = 0x30000000;
    constexpr u32 ecam_bus_bytes = 0x00100000;

    // PCIe 32-bit MMIO window (BARs).
    constexpr u32 pci_mmio_base = 0x40000000;
    constexpr u32 pci_mmio_size = 0x40000000;
} // namespace astia::plat::riscv32_virt
