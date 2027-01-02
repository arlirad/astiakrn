#pragma once

#include <astia/boot.hpp>
#include <astia/common.hpp>

namespace astia::boot::mips::psp {
    // jpcsp gives 64 MiB to every model after the PSP-1000 (01g), and the
    // user window plus the frame pool don't fit in 32 MiB, so the generic
    // kernel needs a 02g or later.
    inline constexpr u64 ram_physical = 0x08000000ull;
    inline constexpr u64 ram_bytes    = 0x04000000ull;

    // jpcsp only lets code in the first 8 MiB of RAM touch MMIO, so the
    // kernel image stays below this. Data can live anywhere.
    inline constexpr u64 kernel_region_end = 0x08800000ull;

    // The kernel heap, above the user window. 12 MiB: the spawn path alone
    // wants 512 KiB contiguous blocks for argument staging.
    inline constexpr u64 heap_base = 0x0a000000ull;
    inline constexpr u64 heap_size = 0x00c00000ull;

    // Every user process runs in this window (src/arch/mips/page_map_nommu.cpp).
    inline constexpr u64 user_window_physical = 0x08800000ull;
    inline constexpr u64 user_window_bytes    = 0x01800000ull;

    // mkkbooti.py --initrd puts a 16-byte header ("ASTIAIRD", size) at the
    // end of the image rounded up to this, and the cpio image right after.
    inline constexpr u64 initrd_alignment = 0x10000ull;
    inline constexpr u64 initrd_max_bytes = 0x00200000ull;

    /// Kernel heap arena (heap_base/heap_size), reached through KSEG0. Set
    /// before kmain_entry.
    extern u64 heap_physical;
    extern u64 heap_bytes;
    extern u64 heap_virtual;

    const astia::boot::boot_info& info();
} // namespace astia::boot::mips::psp

namespace astia::arch {
    void dispatch_irq(u8 irq);
    bool irq_line_masked(u8 irq);
} // namespace astia::arch
