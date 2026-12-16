#include "page_map.hpp"

#include "csr.hpp"

namespace astia::arch::riscv64::page_map {
    namespace {
        constexpr u64 entries             = 512;
        constexpr u64 entry_size          = 8;
        constexpr u64 table_size          = entries * entry_size;
        constexpr u64 gigapage_shift      = 30;
        constexpr u64 gigapage_index_mask = entries - 1;
        constexpr u64 page_shift          = 12;
        constexpr u64 satp_mode_sv39      = 8;

        constexpr u64 pte_valid    = 1u << 0;
        constexpr u64 pte_read     = 1u << 1;
        constexpr u64 pte_write    = 1u << 2;
        constexpr u64 pte_execute  = 1u << 3;
        constexpr u64 pte_global   = 1u << 5;
        constexpr u64 pte_accessed = 1u << 6;
        constexpr u64 pte_dirty    = 1u << 7;

        // Read/write device memory (UART, PLIC, CLINT): never executable.
        constexpr u64 device_flags =
            pte_valid | pte_read | pte_write | pte_accessed | pte_dirty;
        // Normal RAM: read/write/execute, global.
        constexpr u64 normal_flags = pte_valid | pte_read | pte_write | pte_execute |
                                     pte_global | pte_accessed | pte_dirty;

        alignas(table_size) u64 root_table[entries]{};

        [[nodiscard]] u64 satp_value() {
            return (satp_mode_sv39 << 60) |
                   (reinterpret_cast<u64>(root_table) >> page_shift);
        }
    } // namespace

    void map_gigapage(u64 virtual_address, u64 physical_address, u64 flags) {
        const u64 index = (virtual_address >> gigapage_shift) & gigapage_index_mask;

        root_table[index] = ((physical_address >> page_shift) << 10) | flags | pte_valid;
    }

    bool enable_identity(u64 ram_base, u64 ram_size) {
        if ((ram_base % gigapage_size) != 0 || ram_size == 0)
            return false;

        // Every device window below RAM (CLINT, PLIC, UART, PCIe) is
        // identity-mapped as device memory.
        for (u64 address = 0; address < ram_base; address += gigapage_size) {
            map_gigapage(address, address, device_flags);
        }

        // RAM is normal memory; map every gigapage the window touches.
        const u64 ram_end = ram_base + ram_size;

        for (u64 address = ram_base; address < ram_end; address += gigapage_size) {
            map_gigapage(address, address, normal_flags);
        }

        csr::write_satp(satp_value());
        csr::fence_vma();

        return true;
    }
} // namespace astia::arch::riscv64::page_map
