#pragma once

#include <astia/common.hpp>
#include <astia/mm/memory_map.hpp>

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

    /// Base of the high-half direct map.  Physical memory is reachable at
    /// direct_map_base + physical through lazily inserted hash entries, so
    /// the frame allocator can use RAM beyond the early identity window.
    inline constexpr u64 direct_map_base = 0xD000000000000000ull;

    /// Maximum span reserved for direct-map segments.  Runtime segment
    /// pressure can make the prepared map smaller; the common range query
    /// reports that effective coverage.
    inline constexpr u64 direct_map_span = 0xD0000000ull;

    /// Register the kernel segments that will carry the direct map for
    /// [0, top) and remember which parts of `memory` are usable.  Returns the
    /// highest physical byte that is covered; a caller must not publish
    /// memory above it to the frame allocator.  Idempotent per boot.
    u64 prepare_direct_map(const mm::memory_map& memory, u64 top);

    /// Frame-allocator accessor: a pointer to `physical`, inserting the hash
    /// mapping on first touch.  The early identity window is returned as-is.
    void* direct_map_access(u64 physical);

    /// Map a whole run before the allocator hands it out: callers walk the
    /// returned memory linearly, so mapping only the first touched page is
    /// not enough.  False withdraws the allocation.
    bool direct_map_map_range(u64 physical, usz count);

    /// Map a loader-owned RAM range (initrd, modules, boot data) that the
    /// firmware may describe as reserved rather than usable.
    bool direct_map_map_boot_range(u64 physical, u64 size);

    /// Reverse of direct_map_access() for pointers it returned.
    u64 direct_map_physical(const void* address);
} // namespace astia::arch::ppc64
