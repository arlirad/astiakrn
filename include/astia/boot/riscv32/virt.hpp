#pragma once

#include <astia/common.hpp>

// Typed handoff produced by the RISC-V 32-bit `virt` device-tree parser.  Only
// the fields the early-boot stage consumes are represented; the parser
// validates the untrusted blob before anything here is filled in.
namespace astia::boot::riscv32::virt {
    constexpr u32 console_path_capacity = 128;
    constexpr usz max_memory_regions    = 8;

    struct address_range {
        u64 base = 0;
        u64 size = 0;
    };

    struct boot_info {
        address_range memory[max_memory_regions]{};
        usz           memory_count = 0;

        address_range console{};
        address_range plic{};

        u32 timebase_frequency = 0;
        u32 dtb_size           = 0;
        /// /chosen/linux,initrd-start and -end, 0 when the loader gave none.
        u64 initrd_start = 0;
        u64 initrd_end   = 0;
        /// /chosen/rng-seed raw bytes (QEMU injects one per boot), 0 length
        /// when the loader provided none.
        u8   rng_seed[32]{};
        u32  rng_seed_length = 0;
        char console_path[console_path_capacity]{};
    };
} // namespace astia::boot::riscv32::virt
