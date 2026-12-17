#pragma once

#include <astia/common.hpp>

// Cache maintenance for DMA-visible memory.  The A10 display engine reads the
// framebuffer straight from DRAM, so CPU writes have to leave the data cache
// before the engine can see them.
namespace astia::arch::armv7::cache {
    /// Clean (write back) every data-cache line covering [address, address +
    /// bytes).  The range is rounded out to whole cache lines.  No-op for an
    /// empty range.  Safe to call with interrupts enabled: it only writes
    /// back, never invalidates.
    void clean_data(astia::u64 address, astia::usz bytes);

    /// Clean and invalidate the same range.  Needed when the CPU is about to
    /// read memory a device has written.
    void clean_invalidate_data(astia::u64 address, astia::usz bytes);
} // namespace astia::arch::armv7::cache
