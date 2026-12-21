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

    /// Index of the root whose SLB entries are loaded on this CPU, or
    /// invalid_root_index before any address space has been activated.
    /// Mapping code uses it to keep a non-running address space out of the
    /// hardware SLB.
    u32 active_root_index();

    /// Sentinel for "no root activated yet on this CPU".
    inline constexpr u32 invalid_root_index = 0xffffffffu;

    /// Reload the SLB for root `index`.  Used to put the interrupted address
    /// space back after a fault repair ran under the kernel map.
    void reactivate_root(u32 index);

    /// Service a user segment miss (0x380/0x480): add the segment to the
    /// active address space when it has never seen it, then load it into
    /// this CPU's SLB.  False when `ea` is not a user address, no user
    /// address space is active, or the SLB has no user slot left.
    bool ensure_user_segment(u64 ea);

    /// Dump this CPU's hardware SLB and the kernel/active root segment
    /// tables to the panic log.  Diagnostic for a fatal segment miss.
    void debug_dump_slb_state();
} // namespace astia::arch::ppc64
