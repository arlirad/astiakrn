#pragma once

#include <astia/common.hpp>

// Typed handoff produced by the PowerPC `ppce500` device-tree parser.  Only
// the fields the early-boot stage consumes are represented; the parser
// validates the untrusted blob before anything here is filled in.
namespace astia::boot::ppc::virt {
    inline constexpr usz max_memory_regions = 8;
    inline constexpr usz path_capacity      = 128;
    inline constexpr usz model_capacity     = 64;

    struct address_range {
        u64 base = 0;
        u64 size = 0;
    };

    struct boot_info {
        u32           dtb_address = 0;
        u32           dtb_size    = 0;
        address_range memory[max_memory_regions]{};
        usz           memory_count = 0;
        address_range ccsr{}; ///< SoC/CCSR window in physical space.
        address_range uart{}; ///< Serial node translated to physical.
        u32           uart_clock_hz = 0;
        u32           timebase_hz   = 0;
        u64           initrd_start = 0; ///< /chosen/linux,initrd-start (or initrd-start).
        u64           initrd_end   = 0; ///< /chosen/linux,initrd-end (or initrd-end).
        /// /chosen/rng-seed raw bytes (QEMU injects one per boot), 0 length
        /// when the loader provided none.
        u8   rng_seed[32]{};
        u32  rng_seed_length = 0;
        char model[model_capacity]{};
        char stdout_path[path_capacity]{};
    };

    enum class error : u8 {
        none,
        bad_window,
        walk_failed,
        missing_memory,
        missing_console,
    };

    const char* describe(error value);
} // namespace astia::boot::ppc::virt
