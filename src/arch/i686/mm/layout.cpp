#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/tls.hpp>

namespace astia::arch {
    // i686 M1 layout: flat identity.  The image links at its physical address
    // (1 MiB) and the direct map is the identity, so kernel_base + phys is
    // phys.  M2 moves to the classic 3 GiB/1 GiB split from
    // <astia/arch/i686/user_layout.hpp>: kernel_base = 0xC0000000 and the
    // image at 0xC0100000 with LMA 1 MiB.
    const u64 kernel_base     = 0;
    const u64 direct_map_base = kernel_base;
    const u64 image_base      = 0;
    // No recursive slot: PAE's 4-entry PDPT has no safe self-mapping, so page
    // tables are reached through the direct map.
    const u64 recursive_base   = 0;
    const u64 direct_map_limit = 1ull << 32;

    bool direct_map_contains(u64 physical, u64 size) {
        return direct_map_range_fits(physical, size, direct_map_limit);
    }

    mmio_window_bounds mmio_window() {
        return {0xE0000000ull, 0xF0000000ull};
    }

    mmio_window_bounds pci_high_window() {
        return {0xF0000000ull, 0xFFC00000ull};
    }

    // i386 TLS variant II: the thread pointer (%gs) points at the end of the
    // static image, the TCB follows it.
    u64 tls_thread_pointer_offset() {
        return 0;
    }
} // namespace astia::arch
