#include "page_map.hpp"

#include "csr.hpp"

namespace astia::arch::riscv32::page_map {
    namespace {
        constexpr u32 entries             = 1024;
        constexpr u32 entry_size          = 4;
        constexpr u32 table_size          = entries * entry_size;
        constexpr u32 megapage_shift      = 22;
        constexpr u32 megapage_index_mask = entries - 1;
        constexpr u32 page_shift          = 12;
        constexpr u32 satp_mode_sv32      = 1;

        constexpr u32 pte_valid    = 1u << 0;
        constexpr u32 pte_read     = 1u << 1;
        constexpr u32 pte_write    = 1u << 2;
        constexpr u32 pte_execute  = 1u << 3;
        constexpr u32 pte_global   = 1u << 5;
        constexpr u32 pte_accessed = 1u << 6;
        constexpr u32 pte_dirty    = 1u << 7;

        // Read/write device memory (UART, PLIC, CLINT): never executable.
        constexpr u32 device_flags =
            pte_valid | pte_read | pte_write | pte_accessed | pte_dirty;
        // Normal RAM: read/write/execute, global.
        constexpr u32 normal_flags = pte_valid | pte_read | pte_write | pte_execute |
                                     pte_global | pte_accessed | pte_dirty;

        alignas(table_size) u32 root_table[entries]{};

        [[nodiscard]] u32 satp_value() {
            const u32 root_ppn =
                static_cast<u32>(reinterpret_cast<usz>(root_table)) >> page_shift;

            return (satp_mode_sv32 << 31) | root_ppn;
        }
    } // namespace

    void map_megapage(u32 virtual_address, u32 physical_address, u32 flags) {
        // A megapage leaf must be 4 MiB aligned in both dimensions.
        if (((virtual_address | physical_address) & (megapage_size - 1)) != 0)
            return;

        const u32 index = (virtual_address >> megapage_shift) & megapage_index_mask;
        const u32 ppn   = physical_address >> page_shift;

        root_table[index] = (ppn << 10) | flags;
    }

    bool enable_identity(u64 ram_base, u64 ram_size) {
        constexpr u64 address_space_size = u64{1} << 32;

        if (ram_size == 0 || ram_base % megapage_size != 0 ||
            ram_base >= address_space_size || ram_size > address_space_size - ram_base)
            return false;

        const u64 ram_end = ram_base + ram_size;

        // Rebuild from a clean root so a second call cannot keep stale leaves.
        for (u32 index = 0; index < entries; ++index) {
            root_table[index] = 0;
        }

        // Every device window below RAM (CLINT, PLIC, UART, PCIe) is
        // identity-mapped as device memory.
        for (u64 address = 0; address < ram_base; address += megapage_size) {
            map_megapage(static_cast<u32>(address), static_cast<u32>(address),
                         device_flags);
        }

        // RAM is normal memory; map every megapage the window touches.
        for (u64 address = ram_base; address < ram_end; address += megapage_size) {
            map_megapage(static_cast<u32>(address), static_cast<u32>(address),
                         normal_flags);
        }

        csr::write_satp(satp_value());
        csr::fence_vma();

        return true;
    }
} // namespace astia::arch::riscv32::page_map
