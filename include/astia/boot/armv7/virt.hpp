#pragma once

#include <astia/common.hpp>

// Typed handoff produced by the ARMv7 `virt` device-tree parser.  Only the
// fields the early-boot stage consumes are represented; the parser validates
// the untrusted blob before anything here is filled in.
namespace astia::boot::armv7::virt {
    constexpr u32 console_path_capacity = 128;
    constexpr u32 cmdline_capacity      = 256;
    constexpr usz max_memory_regions    = 8;

    struct address_range {
        u64 base = 0;
        u64 size = 0;
    };

    struct boot_info {
        address_range memory[max_memory_regions]{};
        usz           memory_count = 0;

        address_range initrd{};

        address_range console{};
        address_range gic_distributor{};
        address_range gic_cpu_interface{};

        u32  dtb_size = 0;
        char console_path[console_path_capacity]{};
        char cmdline[cmdline_capacity]{};
    };
} // namespace astia::boot::armv7::virt
