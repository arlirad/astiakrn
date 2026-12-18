#pragma once

#include <astia/boot.hpp>
#include <astia/common.hpp>

namespace astia::boot::mips::malta {
    /// Contiguous physical arena reserved for the kernel heap and reached
    /// through the KSEG0 direct map.  Exception context may touch kernel heap
    /// objects (signal state, locks), so the heap must never depend on a TLB
    /// refill that would nest inside an exception.
    inline constexpr astia::u64 heap_physical = 0x08000000ull;
    inline constexpr astia::u64 heap_bytes    = 0x02000000ull; // 32 MiB
    inline constexpr astia::u64 heap_virtual  = 0x80000000ull + heap_physical;

    /// Boot info parsed from the Malta/YAMON handoff; valid for the life of
    /// the kernel.
    const astia::boot::boot_info& info();
} // namespace astia::boot::mips::malta

namespace astia::arch {
    /// Run the handler (and callbacks) registered for one IRQ line.  Skips a
    /// line whose masked flag is set.
    void dispatch_irq(u8 irq);

    /// Whether mask_irq_handler marked the line masked.
    bool irq_line_masked(u8 irq);
} // namespace astia::arch
