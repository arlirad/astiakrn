#pragma once

#include <astia/common.hpp>

namespace astia::arch {
    inline bool direct_map_range_fits(u64 physical, u64 size, u64 limit) {
        return size == 0 || (physical < limit && size <= limit - physical);
    }

    /// True when [physical, physical + size) is reachable through the
    /// architecture's direct map.  The query is the authority for sparse or
    /// lazily populated maps; `direct_map_limit` only describes the maximum
    /// physical offset the virtual window can represent.
    bool direct_map_contains(u64 physical, u64 size);

    /// Lowest virtual address of the kernel's address space, provided by the
    /// selected arch (src/arch/<arch>/layout.cpp): the start of the canonical
    /// higher half on x86_64 (0xFFFF800000000000). It is also the direct-map
    /// base on ports whose kernel and direct-map windows are the same.
    extern const u64 kernel_base;

    /// Virtual base of the direct physical map.  Usually this is `kernel_base`;
    /// ports with a low identity kernel window and a separate high direct map
    /// publish the high alias here.
    extern const u64 direct_map_base;

    /// Where the kernel image itself is linked, provided by the selected
    /// arch. Separate from kernel_base because static code/data must sit in
    /// the top 2 GiB for -mcmodel=kernel sign-extended addressing (x86_64:
    /// 0xFFFFFFFF80000000); the image lives at `image_base + physical
    /// address`. Must match the linker script
    /// (cmake/linker/virt-x86_64.ld) and the boot page tables (boot.S).
    extern const u64 image_base;

    /// Window opened by the arch's recursive-mapping slot, provided by the
    /// selected arch: every page map reserves that one top-level slot
    /// pointing back at its *own* root, so the tables of the active address
    /// space become reachable by arithmetic on virtual addresses alone —
    /// table access needs no 1:1 (identity) mapping. 0 when the arch has
    /// no such window (x86_64: PML4 slot 510 << 39 = 0xFFFFFF0000000000;
    /// see src/arch/x86_64/mm/page_map.cpp).
    extern const u64 recursive_base;

    /// Maximum exclusive physical-offset limit representable by the direct
    /// map.  Consumers must call direct_map_contains() before dereferencing a
    /// range because sparse and runtime-limited maps may cover less.
    extern const u64 direct_map_limit;
} // namespace astia::arch
