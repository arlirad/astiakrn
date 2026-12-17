#pragma once

#include <astia/common.hpp>

// Fixed addresses of the QEMU `virt` RISC-V machine before the DTB has been
// parsed.  The stage re-resolves the console and interrupt controller from the
// device tree once it is validated; these constants only make the first
// diagnostic possible.
namespace astia::plat::riscv64_virt {
    constexpr u64 ram_base   = 0x80000000;
    constexpr u64 ram_window = 0x80000000;

    constexpr u64 uart_base  = 0x10000000;
    constexpr u64 uart_size  = 0x100;
    constexpr u64 uart_clock = 3686400;

    constexpr u64 plic_base = 0x0c000000;
    constexpr u64 plic_size = 0x400000;

    constexpr u64 clint_base = 0x02000000;


    constexpr u32 max_harts = 8;
} // namespace astia::plat::riscv64_virt
