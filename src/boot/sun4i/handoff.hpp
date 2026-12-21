#pragma once

#include <astia/common.hpp>

// Validated u-boot handoff for the Allwinner A10.  The port accepts both the
// legacy ATAGS protocol (r2 points at an ATAG_CORE chain) and a flattened
// device tree; the boot code never trusts the pointer before checking a
// magic word inside the DRAM window.
namespace astia::boot::armv7::sun4i {
    constexpr u32 cmdline_capacity   = 256;
    constexpr u32 max_memory_regions = 8;

    struct address_range {
        u64 base = 0;
        u64 size = 0;
    };

    enum class handoff_kind : u8 {
        none,
        atags,
        fdt,
    };

    struct boot_info {
        address_range memory[max_memory_regions]{};
        u32           memory_count = 0;

        address_range initrd{};
        address_range console{};

        handoff_kind kind     = handoff_kind::none;
        u32          dtb_size = 0;
        /// Physical base of the flattened device tree, kept next to its size:
        /// the platform bus walks it after the early boot code is gone.
        u64 dtb_base = 0;

        /// Highest DRAM address the port will use (end of the last memory
        /// region, or the QEMU default when the handoff carries none).
        u64 ram_limit = 0;

        char cmdline[cmdline_capacity]{};
    };

    /// Classify and parse the handoff pointer `hint` (the r2 value).  Only
    /// blobs inside the A10 DRAM window with a recognized magic are read;
    /// anything else leaves `info.kind` as `none` and the caller applies
    /// platform defaults.
    void parse(u32 hint, boot_info& info);

    /// Parse one in-memory blob of at most `window` readable bytes: ATAGS or
    /// FDT, decided by magic.  The pointer half of parse() after validation;
    /// host tests drive this directly.
    void parse_blob(const u8* blob, u32 window, boot_info& info);
} // namespace astia::boot::armv7::sun4i
