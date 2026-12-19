#pragma once

#include <astia/common.hpp>

// ppc64 hash-MMU configuration shared by the boot stage and the generic
// page-map implementation.
namespace astia::arch::ppc64 {
    /// Publish the hypervisor HPT size (device-tree ibm,pft-size) before the
    /// page map is used.  Also seeds the ESID-0 segment used by the early
    /// identity map.
    void configure_hash_mmu(u32 htab_shift);

    /// Create the kernel page map (idempotent).  Called before kmain_entry.
    bool initialize_kernel_page_map();

    u32 hash_htab_shift();

    /// H_ENTER status of the last failed page-map insertion (debug aid).
    u64 last_hash_error();

    /// Effective address of the last page_map::invalidate() call, page
    /// aligned.  Diagnostic for the boot smoke: the tlbiel operand must be
    /// the requested page, not a masked segment base.
    u64 last_tlb_invalidate_ea();
} // namespace astia::arch::ppc64
