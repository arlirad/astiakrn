#pragma once

#include <astia/common.hpp>

// Fixed addresses of the QEMU `virt` ARM machine before the DTB has been
// parsed.  The stage re-resolves the console and interrupt controller from the
// device tree once it is validated; these constants only make the first
// diagnostic possible.
namespace astia::plat::armv7_virt {
    constexpr u64 ram_base      = 0x40000000;
    constexpr u64 ram_window    = 0x40000000;
    constexpr u64 pl011_base    = 0x09000000;
    constexpr u64 pl011_size    = 0x1000;
    constexpr u64 pl011_clock   = 24000000;
    constexpr u64 gic_dist_base = 0x08000000;
    constexpr u64 gic_dist_size = 0x10000;
    constexpr u64 gic_cpu_base  = 0x08010000;
    constexpr u64 gic_cpu_size  = 0x2000;
} // namespace astia::plat::armv7_virt
