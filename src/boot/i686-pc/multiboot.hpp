#pragma once

#include <astia/boot.hpp>
#include <astia/common.hpp>

// Multiboot1 handoff for the i686 PC port.  The information structure is the
// one QEMU's -kernel loader (or GRUB) passes in %ebx; this translates it into
// the bootloader-agnostic astia::boot::boot_info the rest of the kernel sees.

namespace astia::boot::i686::pc {
    /// Parse the Multiboot1 information structure at `address` into `out`.
    /// False when the structure is absent or a range is inconsistent.
    bool parse_multiboot1(u32 address, boot_info& out);
} // namespace astia::boot::i686::pc
