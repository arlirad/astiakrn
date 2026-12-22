#pragma once

#include <astia/common.hpp>

// Sv39 identity map for the RISC-V 64-bit bring-up stage.  One root table
// holds 1 GiB leaf entries, which is enough to cover every device window below
// RAM and the RAM itself on the QEMU virt machine.
namespace astia::arch::riscv64::page_map {
    constexpr u64 gigapage_size = 0x40000000;

    /// Install one 1 GiB gigapage mapping `virtual_address` to
    /// `physical_address`.  Both must be 1 GiB aligned; otherwise nothing is
    /// installed and false is returned.
    [[nodiscard]] bool map_gigapage(u64 virtual_address, u64 physical_address, u64 flags);

    /// Build an identity map with device memory below `ram_base` and normal
    /// RAM for `ram_size` bytes at `ram_base`, then enable Sv39.  Returns false
    /// when the window is empty, `ram_base` is not gigapage aligned, or the
    /// window does not fit in the Sv39 identity half.  The final partial
    /// gigapage is mapped at 2 MiB granularity.
    bool enable_identity(u64 ram_base, u64 ram_size);

#if defined(ASTIA_HOST_TEST)
    /// Test hook: the bring-up root table, one entry per gigapage, so host
    /// tests can inspect the installed leaves.
    u64* root_table_entries();
#endif
} // namespace astia::arch::riscv64::page_map
