#include "mmu.hpp"

#include "memory_policy.hpp"

namespace astia::arch::armv7::mmu {
    namespace {
        constexpr u32 section_size    = 0x100000;
        constexpr u32 table_entries   = 4096;
        constexpr u32 table_alignment = table_entries * 4;

        constexpr u32 descriptor_section   = 0x2;
        constexpr u32 descriptor_b         = 1u << 2;
        constexpr u32 descriptor_c         = 1u << 3;
        constexpr u32 descriptor_xn        = 1u << 4;
        constexpr u32 descriptor_domain    = 0u << 5;
        constexpr u32 descriptor_ap_full   = 3u << 10;
        constexpr u32 descriptor_s         = 1u << 16;
        constexpr u32 descriptor_tex_shift = 12;

        // TEX=001, C=1, B=1: outer and inner write-back write-allocate.
        // Shareable only on a multiprocessor port (see memory_policy.hpp).
        constexpr u32 normal_attributes =
            descriptor_b | descriptor_c | (1u << descriptor_tex_shift) |
            descriptor_ap_full | (shareable_normal_memory ? descriptor_s : 0);

        // TEX=000, C=0, B=1: shareable device.
        constexpr u32 device_attributes =
            descriptor_b | descriptor_ap_full | descriptor_s | descriptor_xn;

        alignas(table_alignment) u32 level1_table[table_entries]{};
        u32 direct_map_begin = 0;
        u32 direct_map_end   = 0;

        [[nodiscard]] u32 section_descriptor(u32 base, u32 attributes) {
            return (base & ~(section_size - 1)) | attributes | descriptor_section |
                   descriptor_domain;
        }

        void invalidate_caches_and_tlb() {
            __asm__ volatile("mcr p15, 0, %0, c8, c7, 0" : : "r"(0) : "memory");
            __asm__ volatile("mcr p15, 0, %0, c7, c5, 0" : : "r"(0) : "memory");
            __asm__ volatile("dsb");
            __asm__ volatile("isb");
        }
    } // namespace

    void map_normal(u32 base) {
        level1_table[base / section_size] = section_descriptor(base, normal_attributes);
    }

    void map_device(u32 base) {
        level1_table[base / section_size] = section_descriptor(base, device_attributes);
    }

    namespace {
        bool valid_range(u32 base, u32 limit) {
            return (base % section_size) == 0 && (limit % section_size) == 0 &&
                   base <= limit;
        }
    } // namespace

    bool map_normal_range(u32 base, u32 limit) {
        if (!valid_range(base, limit))
            return false;

        for (u32 address = base; address < limit; address += section_size) {
            map_normal(address);
        }

        return true;
    }

    bool map_device_range(u32 base, u32 limit) {
        if (!valid_range(base, limit))
            return false;

        for (u32 address = base; address < limit; address += section_size) {
            map_device(address);
        }

        return true;
    }

    bool enable() {
        u32 sctlr = 0;

        __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));

        // Disable the MMU and the alignment check before changing tables.
        sctlr &= ~(1u | (1u << 1));

        __asm__ volatile("mcr p15, 0, %0, c1, c0, 0" : : "r"(sctlr) : "memory");

        const u32 table = reinterpret_cast<u32>(level1_table);

        // TTBCR.N = 0: TTBR0 covers the full 32-bit address space.
        __asm__ volatile("mcr p15, 0, %0, c2, c0, 2" : : "r"(0));
        __asm__ volatile("mcr p15, 0, %0, c2, c0, 0" : : "r"(table));

        // Domain 0 is a client domain; the descriptors use it.
        __asm__ volatile("mcr p15, 0, %0, c3, c0, 0" : : "r"(1u));

        invalidate_caches_and_tlb();

        // VBAR is authoritative: high vectors would send every exception
        // to 0xffff0000, which is not mapped here.
        sctlr &= ~(1u << 13);

        // Thumb exception enable: with TE set (some loaders leave it that
        // way) exceptions enter in Thumb state, but the vector table is ARM
        // code - the first IRQ then executes garbage and the board hangs
        // silently.  Force ARM exception entry.
        sctlr &= ~(1u << 30);

        // MMU and caches on.  The Cortex-A8's exclusive monitor only
        // guarantees LDREX/STREX progress on cacheable memory: with the
        // data cache off the slab allocator and the lock-free reference
        // counts retry forever on real silicon (QEMU does not model this).
        sctlr |= 1u | (1u << 2) | (1u << 12);

        __asm__ volatile("mcr p15, 0, %0, c1, c0, 0" : : "r"(sctlr) : "memory");
        __asm__ volatile("isb");

        // Observed on the Allwinner A10 (Cortex-A8): the write that enables
        // the MMU can leave SCTLR.TE (Thumb exception enable) set even
        // though the written value had it clear - the bit reads back with
        // the value latched at reset from the SoC's CFGTE strap.  With TE
        // set, exceptions are entered in Thumb state, and an ARM-state
        // vector table hangs on the first fault or interrupt.  Clear it
        // again now that the MMU is on; the second write sticks.
        u32 after = 0;

        __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(after));

        if ((after & (1u << 30)) != 0) {
            after &= ~(1u << 30);

            __asm__ volatile("mcr p15, 0, %0, c1, c0, 0" : : "r"(after) : "memory");
            __asm__ volatile("isb");
        }

        return true;
    }

    u32* identity_root() {
        return level1_table;
    }

    void configure_direct_map(u32 base, u32 limit) {
        direct_map_begin = base;
        direct_map_end   = limit >= base ? limit : base;
    }

    bool direct_map_contains(u64 physical, u64 size) {
        return size == 0 || (physical >= direct_map_begin && physical < direct_map_end &&
                             size <= static_cast<u64>(direct_map_end) - physical);
    }

    u32 read_sctlr() {
        u32 value = 0;

        __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(value));

        return value;
    }
} // namespace astia::arch::armv7::mmu
