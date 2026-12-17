#pragma once

#include <astia/common.hpp>

// ARMv7-A short-descriptor identity map.  Cortex-A8/A15 without LPAE use the
// 32-bit translation tables, so one 16 KiB level-1 table maps the whole 4 GiB
// address space in 1 MiB sections.
namespace astia::arch::armv7::mmu {
    /// Map one 1 MiB section as normal write-back memory, executable.
    void map_normal(u32 base);

    /// Map one 1 MiB section as shareable device memory, execute-never.
    void map_device(u32 base);

    /// Build the identity map and enable the MMU.  Everything below
    /// `device_limit` is device memory; every mapped RAM section is normal
    /// memory.  Returns false when the section count is out of range.
    bool enable_identity(u32 device_limit, u32 ram_limit);

    /// The 16 KiB level-1 table the identity map lives in.  The generic
    /// page map adopts its entries when it takes over translation.
    u32* identity_root();

    /// SCTLR value, for the post-enable diagnostic.
    u32 read_sctlr();
} // namespace astia::arch::armv7::mmu
