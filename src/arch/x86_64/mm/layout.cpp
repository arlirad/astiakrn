#include <astia/arch/layout.hpp>
#include <astia/arch/mmio.hpp>
#include <astia/arch/tls.hpp>

namespace astia::arch {
    // x86_64 layout (4-level paging):
    //   kernel_base    = start of the canonical higher half (PML4 slot 256,
    //                    PDPT index 0); also the direct physical map
    //                    (virt = base + phys).
    //   image_base     = top 2 GiB, where the kernel image links (PML4 slot
    //                    511, PDPT index 510), so static code/data stay
    //                    reachable through sign-extended addressing
    //                    (-mcmodel=kernel).
    //   recursive_base = window of PML4 slot 510, which every page map
    //                    reserves to point back at its own root (recursive
    //                    mapping: table access without 1:1 windows).
    // Must agree with boot.S (boot page tables) and
    // cmake/linker/virt-x86_64.ld.
    const u64 kernel_base      = 0xFFFF800000000000ull;
    const u64 direct_map_base  = kernel_base;
    const u64 image_base       = 0xFFFFFFFF80000000ull;
    const u64 recursive_base   = 0xFFFFFF0000000000ull;
    const u64 direct_map_limit = 1ull << 39;

    bool direct_map_contains(u64 physical, u64 size) {
        return direct_map_range_fits(physical, size, direct_map_limit);
    }

    mmio_window_bounds mmio_window() {
        return {0xFFFFC00000000000ull, 0xFFFFF00000000000ull};
    }

    // BARs above the direct-map limit cannot be reached through
    // `kernel_base + phys`; they are mapped in the free top-level slots
    // between the generic MMIO window (ends at slot 480) and the recursive
    // window (slot 510).  The base is derived from `mmio_window()`'s limit.
    mmio_window_bounds pci_high_window() {
        return {0xFFFFF00000000000ull, 0xFFFFFF0000000000ull};
    }

    // x86_64 uses TLS variant II: the static image ends at %fs, the TCB
    // follows it.
    u64 tls_thread_pointer_offset() {
        return 0;
    }
} // namespace astia::arch
