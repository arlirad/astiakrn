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

    /// Map every 1 MiB section of [base, limit) as normal memory.  Both
    /// ends must be section aligned; addresses outside the range stay
    /// unmapped.
    bool map_normal_range(u32 base, u32 limit);

    /// Map every 1 MiB section of [base, limit) as device memory.
    bool map_device_range(u32 base, u32 limit);

    /// Enable the MMU on the identity root assembled by the range helpers.
    bool enable();

    /// The 16 KiB level-1 table the identity map lives in.  The generic
    /// page map adopts its entries when it takes over translation.
    u32* identity_root();

    /// SCTLR value, for the post-enable diagnostic.
    u32 read_sctlr();
} // namespace astia::arch::armv7::mmu
