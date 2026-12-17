#pragma once

#include <astia/common.hpp>

// Typed firmware handoff for the sun4m SPARC V8 QEMU target.
//
// OpenBIOS is an IEEE 1275 Open Firmware implementation; on SPARC it enters
// the client with a Sun style romvec pointer in %o0 (the structure described
// by arch/sparc32/openprom.h in OpenBIOS), not a flattened device tree.  The
// boot stage parses that romvec through its node operations and keeps only
// the fields this port acts on.
namespace astia::boot::sparc::sun4m {
    /// Maximum memory banks kept from the /memory node.
    inline constexpr u32 max_memory_ranges = 8;

    /// Expected romvec magic cookie (LINUX_OPPROM_MAGIC in OpenBIOS).
    inline constexpr u32 romvec_magic = 0x10010407;

    struct memory_range {
        u32 base = 0;
        u32 size = 0;
    };

    struct boot_info {
        /// Address of the Sun romvec handed over in %o0.
        u32 romvec          = 0;
        u32 magic           = 0;
        u32 rom_version     = 0;
        u32 plugin_revision = 0;
        u32 print_revision  = 0;
        /// Root phandle returned by the first next-node operation.
        u32          root_node    = 0;
        u32          memory_count = 0;
        memory_range memory[max_memory_ranges]{};
        /// PROM-mapped console address, as published by the /chosen node.
        u32 console_prom_address = 0;
        /// Firmware blocking putchar entry point from the romvec.
        u32 putchar = 0;
        /// Physical ESCC ttya base used once the port owns the MMU.
        u32 console_base = 0;
        /// CPU clock in Hz from the root clock-frequency property.
        u32 cpu_clock_hz = 0;
        /// Slavio system counter/timer base.
        u32 timer_base = 0;
        /// Slavio interrupt controller windows.
        u32 interrupt_cpu_base    = 0;
        u32 interrupt_master_base = 0;
        /// QEMU fw_cfg initrd placement for a direct sun4m ELF boot.
        u32 initrd_base = 0;
        u32 initrd_size = 0;
    };
} // namespace astia::boot::sparc::sun4m
