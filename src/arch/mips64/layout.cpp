#include <astia/arch/layout.hpp>

// MIPS64 address-space constants.
//
// The kernel runs in KSEG0, the fixed unmapped window whose 64-bit base is
// 0xffffffff80000000.  Physical address `p` is therefore reachable at
// kernel_base + p for the first 512 MiB of physical space.  The image itself
// is linked at image_base (KSEG0 + 1 MiB) and MIPS has no recursive page-table
// slot, so recursive_base stays zero.
namespace astia::arch {
    const u64 kernel_base      = 0xffffffff80000000ull;
    const u64 direct_map_base  = kernel_base;
    const u64 image_base       = 0xffffffff80100000ull;
    const u64 recursive_base   = 0;
    const u64 direct_map_limit = 0x20000000ull; // KSEG0 window: 512 MiB.

    bool direct_map_contains(u64 physical, u64 size) {
        return direct_map_range_fits(physical, size, direct_map_limit);
    }
} // namespace astia::arch
