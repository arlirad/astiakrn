#pragma once

#include <astia/common.hpp>

// Sv32 identity map for the RISC-V 32-bit bring-up stage.  One root table holds
// 1024 4 MiB megapage leaves, which is enough to cover every device window
// below RAM and the RAM itself on the QEMU virt machine.
namespace astia::arch::riscv32::page_map {
    constexpr u32 megapage_size = 0x400000;

    /// Install one 4 MiB megapage mapping `virtual_address` to
    /// `physical_address`.  Both must be 4 MiB aligned.
    void map_megapage(u32 virtual_address, u32 physical_address, u32 flags);

    /// Build an identity map with device memory below `ram_base` and normal
    /// RAM for `ram_size` bytes at `ram_base`, then enable Sv32.  Returns false
    /// when the window is not megapage aligned or does not fit the 32-bit
    /// address space.
    bool enable_identity(u64 ram_base, u64 ram_size);
} // namespace astia::arch::riscv32::page_map
