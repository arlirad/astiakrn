#pragma once

#include <astia/boot.hpp>
#include <astia/boot/sparc/sun4m.hpp>
#include <astia/common.hpp>

namespace astia::boot::sparc::sun4m {
    /// Translate the romvec handoff into the bootloader-agnostic boot info.
    /// The memory banks become usable regions; the kernel image, the PROM
    /// window and the on-board I/O window are added as reserved/MMIO so the
    /// frame allocator never hands them out.
    bool fill_boot_info(const boot_info& parsed, astia::boot::boot_info& out);
} // namespace astia::boot::sparc::sun4m
