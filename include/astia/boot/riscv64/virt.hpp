#pragma once

#include <astia/arch/pci_intx.hpp>
#include <astia/common.hpp>

// Typed handoff produced by the RISC-V `virt` device-tree parser.  Only the
// fields the early-boot stage consumes are represented; the parser validates
// the untrusted blob before anything here is filled in.
namespace astia::boot::riscv64::virt {
    constexpr u32 console_path_capacity = 128;
    constexpr usz max_memory_regions    = 8;
    constexpr u32 max_harts             = 8;

    struct address_range {
        u64 base = 0;
        u64 size = 0;
    };

    struct boot_info {
        address_range memory[max_memory_regions]{};
        usz           memory_count = 0;

        address_range console{};
        address_range plic{};
        u32           plic_phandle = 0;

        u64 initrd_start = 0;
        u64 initrd_end   = 0;

        u64 boot_entropy_seed[4]{};
        u32 boot_entropy_words = 0;

        u32                         hart_ids[max_harts]{};
        u32                         hart_count         = 0;
        u32                         timebase_frequency = 0;
        u32                         dtb_size           = 0;
        astia::arch::pci_intx_table pci_intx{};
        char                        console_path[console_path_capacity]{};
    };
} // namespace astia::boot::riscv64::virt
