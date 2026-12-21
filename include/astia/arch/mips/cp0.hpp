#pragma once

#include <astia/common.hpp>

// CP0 register numbers, field encodings and TLB instructions shared by the
// MIPS ports.  Width-dependent fields (EntryLo PFN, EntryHi VPN2, Index) are
// masked by the port that owns them; everything here is common to MIPS32 and
// MIPS64.
namespace astia::arch::mips::cp0 {
    // Register numbers.
    inline constexpr u32 index     = 0;
    inline constexpr u32 random    = 1;
    inline constexpr u32 entry_lo0 = 2;
    inline constexpr u32 entry_lo1 = 3;
    inline constexpr u32 context   = 4;
    inline constexpr u32 page_mask = 5;
    inline constexpr u32 wired     = 6;
    inline constexpr u32 bad_vaddr = 8;
    inline constexpr u32 count     = 9;
    inline constexpr u32 entry_hi  = 10;
    inline constexpr u32 compare   = 11;
    inline constexpr u32 status    = 12;
    inline constexpr u32 cause     = 13;
    inline constexpr u32 epc       = 14;
    inline constexpr u32 ebase     = 15;

    // Status bits.
    inline constexpr u32 status_interrupt_enable = 1u << 0;
    inline constexpr u32 status_exl              = 1u << 1;
    inline constexpr u32 status_erl              = 1u << 2;
    inline constexpr u32 status_ksu_mask         = 0x3u << 3;
    inline constexpr u32 status_ksu_user         = 0x2u << 3;
    inline constexpr u32 status_ux               = 1u << 5;
    inline constexpr u32 status_sx               = 1u << 6;
    inline constexpr u32 status_kx               = 1u << 7;
    inline constexpr u32 status_im_mask          = 0xffu << 8;
    inline constexpr u32 status_bev              = 1u << 22;
    inline constexpr u32 status_cu0              = 1u << 28;
    inline constexpr u32 status_cu1              = 1u << 29;

    // Pre-ERET Status that enters user mode: EXL stays set so the KSU change
    // only takes effect when ERET clears it (writing KSU=user with EXL clear
    // would switch mode on the next instruction, in kernel code), 64-bit user
    // addressing for n64, userspace FPU, interrupts open.
    inline constexpr u32 status_user_entry =
        status_exl | status_cu1 | status_ux | status_ksu_user | status_interrupt_enable;

    constexpr u32 status_im(u32 line) {
        return 1u << (8 + line);
    }

    // Cause bits.
    inline constexpr u32 cause_ip_mask       = 0xffu << 8;
    inline constexpr u32 cause_exc_code_mask = 0x1fu << 2;
    inline constexpr u32 cause_bd            = 1u << 31;

    constexpr u32 cause_ip(u32 line) {
        return 1u << (8 + line);
    }

    // Exception codes.
    inline constexpr u32 exception_interrupt     = 0;
    inline constexpr u32 exception_syscall       = 8;
    inline constexpr u32 exception_breakpoint    = 9;
    inline constexpr u32 exception_tlb_modify    = 1;
    inline constexpr u32 exception_tlb_load      = 2;
    inline constexpr u32 exception_tlb_store     = 3;
    inline constexpr u32 exception_address_load  = 4;
    inline constexpr u32 exception_address_store = 5;

    // EntryLo bits (MIPS32 and MIPS64; PFN width is port-specific).
    inline constexpr u32 entry_lo_global         = 1u << 0;
    inline constexpr u32 entry_lo_valid          = 1u << 1;
    inline constexpr u32 entry_lo_dirty          = 1u << 2;
    inline constexpr u32 entry_lo_cache_shift    = 3;
    inline constexpr u32 entry_lo_cache_mask     = 0x7u << 3;
    inline constexpr u32 entry_lo_cache_cached   = 3u << 3;
    inline constexpr u32 entry_lo_cache_uncached = 2u << 3;
    inline constexpr u32 entry_lo_pfn_shift      = 6;

    // EntryHi bits: VPN2 [63:13], ASID [7:0].  The global bit lives in
    // EntryLo0/EntryLo1, not in EntryHi.
    inline constexpr u32 entry_hi_asid_shift = 0;
    inline constexpr u32 entry_hi_asid_mask  = 0xffu;
    inline constexpr u64 entry_hi_vpn2_mask  = ~static_cast<u64>(0x1fffu);

    // Index bits.
    inline constexpr u32 index_probe_failure = 1u << 31;

    // Config1.
    inline constexpr u32 config1_select = 1;
    // Config1.MMUSize is bits [30:25] (QEMU CP0C1_MMU = 25): one minus the
    // number of TLB entries.
    inline constexpr u32 config1_mmu_size_shift = 25;
    inline constexpr u32 config1_mmu_size_mask  = 0x3fu << 25;

    // PageMask: 0 selects 4 KiB pages.
    inline constexpr u32 page_mask_4k = 0;

    inline u32 read_status() {
        u32 value = 0;

        __asm__ volatile("mfc0 %0, $12" : "=r"(value));

        return value;
    }

    inline void write_status(u32 value) {
        __asm__ volatile("mtc0 %0, $12" : : "r"(value) : "memory");
        __asm__ volatile("ehb");
    }

    inline u32 read_ebase() {
        u32 value = 0;

        __asm__ volatile("mfc0 %0, $15, 1" : "=r"(value));

        return value;
    }

    inline u32 read_config1() {
        u32 value = 0;

        __asm__ volatile("mfc0 %0, $16, 1" : "=r"(value));

        return value;
    }

    // Release 3 protection bits: RI/XI live above the PFN field (bit 31/30
    // in the 32-bit register view) and are writable only when the matching
    // PageGrain enable is set.  The existence is advertised by Config3's
    // RXI/SM bits; writing the enable and reading it back is the spec's
    // portable detection.
    inline constexpr u32 entry_lo_ri    = 1u << 31;
    inline constexpr u32 entry_lo_xi    = 1u << 30;
    inline constexpr u32 page_grain_rie = 1u << 31;
    inline constexpr u32 page_grain_xie = 1u << 30;
    // Config3 is CP0 $16 select 3; RXI (bit 12) reports whether the RI/XI
    // protection bits exist in PageGrain/EntryLo.
    inline constexpr u32 config3_rxi = 1u << 12;

    inline u32 read_config3() {
        u32 value = 0;

        __asm__ volatile("mfc0 %0, $16, 3" : "=r"(value));

        return value;
    }

    inline u32 read_page_grain() {
        u32 value = 0;

        __asm__ volatile("mfc0 %0, $5, 1" : "=r"(value));

        return value;
    }

    inline void write_page_grain(u32 value) {
        __asm__ volatile("mtc0 %0, $5, 1" : : "r"(value) : "memory");
        __asm__ volatile("ehb");
    }

    inline u32 read_index() {
        u32 value = 0;

        __asm__ volatile("mfc0 %0, $0" : "=r"(value));

        return value;
    }

    inline void write_index(u32 value) {
        __asm__ volatile("mtc0 %0, $0" : : "r"(value) : "memory");
    }

    inline u32 read_wired() {
        u32 value = 0;

        __asm__ volatile("mfc0 %0, $6" : "=r"(value));

        return value;
    }

    inline void write_wired(u32 value) {
        __asm__ volatile("mtc0 %0, $6" : : "r"(value) : "memory");
    }

    inline void write_page_mask(u32 value) {
        __asm__ volatile("mtc0 %0, $5" : : "r"(value) : "memory");
    }

#if defined(__mips64)
    // EntryHi/EntryLo are 64-bit registers on MIPS64: a 32-bit write would
    // zero the upper VPN2 half.
    // PFN occupies bits 29:6 in the MIPS64r2 EntryLo layout used here; the
    // mask deliberately stops below the RI/XI bits so a read-back never
    // folds them into a physical address.
    inline constexpr u32 entry_lo_pfn_mask = 0xffffffu << entry_lo_pfn_shift;
    inline constexpr u64 entry_lo_xi64     = 1ull << 62;

    inline u64 read_entry_hi() {
        u64 value = 0;

        __asm__ volatile("dmfc0 %0, $10" : "=r"(value));

        return value;
    }

    inline void write_entry_hi(u64 value) {
        __asm__ volatile("dmtc0 %0, $10" : : "r"(value) : "memory");
    }

    inline void write_entry_lo0(u64 value) {
        __asm__ volatile("dmtc0 %0, $2" : : "r"(value) : "memory");
    }

    inline void write_entry_lo1(u64 value) {
        __asm__ volatile("dmtc0 %0, $3" : : "r"(value) : "memory");
    }

    inline u64 read_entry_lo0() {
        u64 value = 0;

        __asm__ volatile("dmfc0 %0, $2" : "=r"(value));

        return value;
    }

    inline u64 read_entry_lo1() {
        u64 value = 0;

        __asm__ volatile("dmfc0 %0, $3" : "=r"(value));

        return value;
    }
#else
    inline constexpr u32 entry_lo_pfn_mask = 0xfffffu << entry_lo_pfn_shift;

    inline u32 read_entry_hi() {
        u32 value = 0;

        __asm__ volatile("mfc0 %0, $10" : "=r"(value));

        return value;
    }

    inline void write_entry_hi(u32 value) {
        __asm__ volatile("mtc0 %0, $10" : : "r"(value) : "memory");
    }

    inline void write_entry_lo0(u32 value) {
        __asm__ volatile("mtc0 %0, $2" : : "r"(value) : "memory");
    }

    inline void write_entry_lo1(u32 value) {
        __asm__ volatile("mtc0 %0, $3" : : "r"(value) : "memory");
    }

    inline u32 read_entry_lo0() {
        u32 value = 0;

        __asm__ volatile("mfc0 %0, $2" : "=r"(value));

        return value;
    }

    inline u32 read_entry_lo1() {
        u32 value = 0;

        __asm__ volatile("mfc0 %0, $3" : "=r"(value));

        return value;
    }
#endif

    inline void ehb() {
        __asm__ volatile("ehb");
    }

    inline void tlb_write_indexed() {
        // Consume the CP0 writes that set up this operation, then let it
        // complete: both sides of the hazard (Linux's mtc0_tlbw_hazard).
        __asm__ volatile("ehb");
        __asm__ volatile("tlbwi" ::: "memory");
        __asm__ volatile("ehb");
    }

    inline void tlb_write_random() {
        // Consume the CP0 writes that set up this operation, then let it
        // complete: both sides of the hazard (Linux's mtc0_tlbw_hazard).
        __asm__ volatile("ehb");
        __asm__ volatile("tlbwr" ::: "memory");
        __asm__ volatile("ehb");
    }

    inline void tlb_read() {
        // Consume the CP0 writes that set up this operation, then let it
        // complete: both sides of the hazard (Linux's mtc0_tlbw_hazard).
        __asm__ volatile("ehb");
        __asm__ volatile("tlbr" ::: "memory");
        __asm__ volatile("ehb");
    }

    inline void tlb_probe() {
        // Consume the CP0 writes that set up this operation, then let it
        // complete: both sides of the hazard (Linux's mtc0_tlbw_hazard).
        __asm__ volatile("ehb");
        __asm__ volatile("tlbp" ::: "memory");
        __asm__ volatile("ehb");
    }
} // namespace astia::arch::mips::cp0
