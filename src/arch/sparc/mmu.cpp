#include "mmu.hpp"

#include "srmmu_access.hpp"

namespace astia::arch::sparc::mmu {
    namespace {
        // SRMMU register addresses in ASI 0x04 (MMU registers).
        constexpr u32 control_register       = 0x000;
        constexpr u32 context_table_pointer  = 0x100;
        constexpr u32 context_register       = 0x200;
        constexpr u32 fault_status_register  = 0x300;
        constexpr u32 fault_address_register = 0x400;

        // Control register bits.  Writing zero clears the no-fault and
        // boot-mapping bits as well as the enable.
        constexpr u32 control_enable = 1u << 0;

        // PTE bits from the SPARC V8 reference MMU layout.
        constexpr u32 pte_type_pointer = 1;
        constexpr u32 pte_type_page    = 2;
        constexpr u32 pte_cache        = 1u << 7;
        constexpr u32 pte_referenced   = 1u << 5;
        constexpr u32 pte_modified     = 1u << 6;

        // Access permission field: bit 0 write, bit 1 execute, bit 2 no-read.
        // The identity map is kernel-only.  Only ACC=6/7 deny ring 3, and both
        // windows are writable, so both use ACC=7: ACC=6 is read/execute-only
        // even for the supervisor, and ACC=5 still lets user mode read.
        constexpr u32 access_kernel_ram    = access_supervisor_read_write_execute;
        constexpr u32 access_kernel_device = access_supervisor_read_write_execute;

        // Index widths of the SRMMU walk: 8 bits of context, then 8, 6, and 6
        // bits of page-table index; the final table holds 64 PTEs.
        constexpr u32 level0_entries = 256;
        constexpr u32 level1_entries = 64;
        constexpr u32 level2_entries = 64;

        constexpr u32 max_ram             = 0x08000000;
        constexpr u32 max_device          = 0x02000000;
        constexpr u32 level1_pool_entries = 32;
        constexpr u32 level2_pool_entries = 1024;

        alignas(page_size) u32 context_table[level0_entries]{};
        alignas(page_size) u32 level0_table[level0_entries]{};
        alignas(page_size) u32 level1_pool[level1_pool_entries][level1_entries]{};
        alignas(page_size) u32 level2_pool[level2_pool_entries][level2_entries]{};

        u32 level1_used = 0;
        u32 level2_used = 0;

        u32 read_register(u32 address) {
            u32 value = 0;

            __asm__ volatile("lda [%1] 0x04, %0" : "=r"(value) : "r"(address) : "memory");

            return value;
        }

        void write_register(u32 address, u32 value) {
            __asm__ volatile("sta %1, [%0] 0x04" : : "r"(address), "r"(value) : "memory");
        }

        void flush_tlb() {
            constexpr u32 flush_entire = 0x400;
            u32           address      = flush_entire;

            __asm__ volatile("sta %%g0, [%0] 0x03" : : "r"(address) : "memory");
        }

        u32 table_pointer(u32 table_address) {
            return (table_address >> 4) | pte_type_pointer;
        }

        u32 page_entry(u32 physical, u32 access, bool cacheable) {
            return (physical >> 4) | pte_type_page | (access << 2) | pte_referenced |
                   pte_modified | (cacheable ? pte_cache : 0);
        }

        u32* level1_for(u32 level0_index) {
            u32& entry = level0_table[level0_index];

            if ((entry & 3) != pte_type_pointer) {
                if (level1_used == level1_pool_entries)
                    return nullptr;

                entry = table_pointer(reinterpret_cast<u32>(level1_pool[level1_used++]));
            }

            return reinterpret_cast<u32*>((entry & ~3u) << 4);
        }

        u32* level2_for(u32* level1, u32 level1_index) {
            u32& entry = level1[level1_index];

            if ((entry & 3) != pte_type_pointer)
                entry = table_pointer(reinterpret_cast<u32>(level2_pool[level2_used++]));

            return reinterpret_cast<u32*>((entry & ~3u) << 4);
        }

        bool map_page(u32 virtual_address, u32 physical_address, u32 access,
                      bool cacheable) {
            const u32 level0_index = (virtual_address >> 24) & (level0_entries - 1);
            const u32 level1_index = (virtual_address >> 18) & (level1_entries - 1);
            const u32 level2_index = (virtual_address >> 12) & (level2_entries - 1);

            u32* level1 = level1_for(level0_index);

            if (level1 == nullptr)
                return false;

            if ((level1[level1_index] & 3) != pte_type_pointer &&
                level2_used == level2_pool_entries)
                return false;

            u32* ptes = level2_for(level1, level1_index);

            ptes[level2_index] = page_entry(physical_address, access, cacheable);

            return true;
        }
    } // namespace

    bool enable_identity(u32 ram_limit, u32 device_base, u32 device_limit) {
        if (ram_limit == 0 || (ram_limit % page_size) != 0 || ram_limit > max_ram)
            return false;

        if ((device_base % page_size) != 0 || (device_limit % page_size) != 0 ||
            device_base >= device_limit || device_limit - device_base > max_device)
            return false;

        level1_used = 0;
        level2_used = 0;

        for (u32& entry : level0_table) {
            entry = 0;
        }

        for (u32& entry : context_table) {
            entry = 0;
        }

        // One context entry for this stage; the SRMMU selects it with the
        // context register.
        context_table[1] = table_pointer(reinterpret_cast<u32>(level0_table));

        for (u32 address = 0; address < ram_limit; address += page_size) {
            if (!map_page(address, address, access_kernel_ram, true))
                return false;
        }

        for (u32 address = device_base; address < device_limit; address += page_size) {
            if (!map_page(address, address, access_kernel_device, false))
                return false;
        }

        /*
         * Point of no return: the PROM's address space disappears here, so
         * the tables above must be complete before the MMU is disabled.  The
         * context and context-table registers may only be changed while the
         * MMU is off; writing them under the PROM's tables would pull the
         * mapping out from under the executing code.
         */
        __asm__ volatile("sta %%g0, [%%g0] 0x04" ::: "memory");
        __asm__ volatile("nop; nop; nop");

        write_register(context_register, 1);
        write_register(context_table_pointer, reinterpret_cast<u32>(context_table) >> 4);
        flush_tlb();

        write_register(control_register, control_enable);

        __asm__ volatile("nop; nop; nop" ::: "memory");

        return true;
    }

    u32 read_control() {
        return read_register(control_register);
    }

    u32 read_context() {
        return read_register(context_register);
    }

    u32 read_fault_status() {
        return read_register(fault_status_register);
    }

    u32 read_fault_address() {
        return read_register(fault_address_register);
    }

    u32* kernel_context_table() {
        return context_table;
    }

    u32 kernel_context() {
        return 1;
    }

    u32* kernel_level0() {
        return level0_table;
    }
} // namespace astia::arch::sparc::mmu
