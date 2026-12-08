#pragma once

#include <astia/boot.hpp>
#include <astia/boot/aarch64/virt.hpp>
#include <astia/common.hpp>

namespace astia::boot::aarch64::virt {
    /// Merge the FDT memory/reserved maps and the cmdline/initrd into the
    /// bootloader-agnostic boot info.  `parsed` must outlive `out` because
    /// `out.cmdline` points at the parsed buffer.
    bool fill_boot_info(const boot_info& parsed, astia::boot::boot_info& out);
} // namespace astia::boot::aarch64::virt
