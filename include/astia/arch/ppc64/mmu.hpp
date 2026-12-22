#pragma once

#include <astia/common.hpp>

// Minimal PPC64 hash-MMU identity map for the pseries bring-up stage.
//
// Under PAPR the hypervisor owns the hash page table, so the stage does not
// write SDR1: it inserts 4 KiB HPTEs with H_ENTER, loads one 256 MiB SLB entry
// for ESID 0, and then sets MSR[IR|DR].  This is an early-boot map, not a
// general virtual-memory manager.
namespace astia::arch::ppc64 {
    // The hash HPTE encoding below is written for the 4 KiB base page.  The
    // kernel page geometry comes from common.hpp (the ppc64 build selects
    // ASTIA_PAGE_SIZE_OVERRIDE=4096); derive it rather than duplicating it.
    constexpr u64 base_page_size = astia::mm::page_size;
    static_assert(base_page_size == 4096,
                  "ppc64 hash-MMU HPTE encoding is implemented for 4 KiB pages");

    /// Physical memory covered by the early identity map (ESID 0).  The
    /// generic kernel extends it only through the hash page map, so boot data
    /// below this limit is reachable at its physical address while frames
    /// above it are reached through the high-half direct map.
    inline constexpr u64 early_identity_bytes = 64 * 1024 * 1024;
    constexpr u32        min_htab_shift       = 18;
    constexpr u32        max_htab_shift       = 46;
    constexpr u64        slb_esid_valid       = 0x0000000008000000;
    constexpr u64        slb_vsid_kernel      = 0x0000000000000400;

    enum class mmu_error : u8 {
        none,
        invalid_htab_shift,
        unaligned_range,
        empty_range,
        map_too_large,
        hpte_enter_failed,
    };

    const char* describe(mmu_error value);

    struct identity_map {
        u32 htab_shift  = 0;
        u64 htab_size   = 0;
        u64 hash_mask   = 0;
        u64 vsid        = 0;
        u64 pages       = 0;
        u64 bytes       = 0;
        u64 last_status = 0;
    };

    /// Insert an identity mapping for [base, base+size) and load the ESID-0
    /// SLB entry.  `htab_shift` is the log2 of the hypervisor HPT size.
    mmu_error map_identity(u64 base, u64 size, u32 htab_shift, identity_map& result);

    /// Set MSR[IR|DR].  Every address the caller touches afterwards must be
    /// inside the identity map.  Returns the MSR observed before and after the
    /// write so the caller can report whether the bits stuck.
    struct translation_state {
        u64 before = 0;
        u64 after  = 0;
    };

    translation_state enable_translation();

    /// Prove translation is really active: map ESID 0x10000000 page 0 onto the
    /// physical page holding `source_ea`, then compare the word read through
    /// the alias with the word read at the source.  A real translation makes
    /// them equal; real mode reads unrelated RAM at 0x10000000.
    struct alias_proof {
        bool equal        = false;
        u64  source_value = 0;
        u64  alias_value  = 0;
    };

    alias_proof prove_translation_alias(u64 source_ea, u32 htab_shift);

    /// When LPCR[AIL] is non-zero the interrupt vectors move to
    /// 0xC000000000004000+offset and are entered with translation on.  Map
    /// that window onto the real-mode vector page so both AIL modes reach the
    /// same handlers.  This is a no-op if AIL is zero.
    struct ail_window {
        u64 effective_base       = 0xC000000000000000ULL;
        u64 vector_effective     = 0xC000000000004000ULL;
        u64 vector_real          = 0;
        u64 image_effective_base = 0xC000000000400000ULL;
        u64 image_real_base      = 0x400000;
        u64 pages                = 0;
        u32 slb_index            = 2;
        u64 last_status          = 0;
    };

    mmu_error map_ail_window(u32 htab_shift, u64 image_end, ail_window& result);

    u64 read_msr();

    /// ESID/VSID words of SLB entry `index`, for diagnostics.
    u64 read_slb_esid(u32 index);
    u64 read_slb_vsid(u32 index);
} // namespace astia::arch::ppc64
