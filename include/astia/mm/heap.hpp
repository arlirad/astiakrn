#pragma once

#include <astia/arch/page_map.hpp>
#include <astia/common.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/optional.hpp>

namespace astia::mm::heap {
    /// How the arch makes a heap page reachable: a plain function pointer
    /// (the project convention — no interface to implement), so mm never
    /// sees the page map itself. Returns false if the mapping failed.
    using map_fn = bool (*)(u64 virt, u64 phys);

    /// Optional rollback hook for init().  For one page previously installed
    /// by map_fn it must remove the mapping AND release the backing frame to
    /// the frame allocator (the arch page map knows the physical address).
    /// Without it a failed init leaves the heap unpublished and the pages
    /// leaked, which the boot treats as fatal anyway.
    using unmap_fn = void (*)(u64 virt);

    /// Make [virt, virt + pages * page) addressable without backing it:
    /// build the page-table hierarchy so a later map_fn() is only a leaf
    /// update.  nullptr keeps the old behaviour, where map_fn() maps on
    /// demand and init() backs the whole region up front.
    using prepare_fn = bool (*)(u64 virt, usz pages);

    /// The heap's virtual window size; the arch paging step publishes the
    /// window address (image window, right after the kernel image).
    ///
    /// This is a virtual limit, not a boot-time physical cost any more for
    /// the slab arena: with a prepare_fn the tables are built up front
    /// (64 KiB per 32 MiB) but a slab's frames are taken from the kernel
    /// allocator only when the slab is carved.  The large region is still
    /// backed during init().  The window has to hold what used to live in
    /// BSS: sixteen AIO ring slots (~14.8 MiB), the RCU domain (~1.5 MiB)
    /// and the per-CPU resume queues, plus ordinary allocations.  The
    /// writable overlay's node table grows with package installs; it
    /// reaches 8 MiB for the gcc package, so 40 MiB covers that and the
    /// file metadata without taking memory the SMP boot tests need.
    inline constexpr bytes_t region_bytes = 32_mib;

    /// Backing-page size used while wiring up the region.
    inline constexpr usz page_bytes = page_size;

    /// Register the region. The arch paging step calls this before init();
    /// init() then backs `base` page by page through `map`, taking the
    /// frames from the kernel frame allocator.
    void configure(void* base, usz bytes, map_fn map, unmap_fn unmap = nullptr,
                   prepare_fn prepare = nullptr);

    /// Boot-time rollback hook for ports whose heap window is backed by
    /// kernel_page_map(): unmap the page and release its frame.  It runs
    /// single-threaded (no lock is held).  Inline so a host test that links the
    /// heap but never rolls back does not need the arch page map.
    inline void unmap_kernel_page(u64 virt) {
        arch::page_map* map = arch::kernel_page_map();

        if (map == nullptr || !map->valid())
            return;

        const u64 physical = map->translate(virt);

        // Unmap before releasing: while the PTE still maps the frame another
        // allocation could take it and this VA would still reach it.  If the
        // unmap fails the frame stays mapped, so it must not be released.
        if (!map->unmap(virt))
            return;

        if (physical != arch::page_map::invalid)
            kernel_frames().release(physical & ~static_cast<u64>(page_mask), 1);
    }

    /// Back the region with frames and build the free list. Registered as a
    /// DAG step (needs "paging"); also callable directly in tests.  Idempotent
    /// after success; configure() resets it.
    bool init();

    bool ready();

    /// Whether `ptr` lies inside the configured heap window.  Callers use it
    /// to validate an address before dereferencing it; it says nothing about
    /// whether an allocation starts there.
    bool contains(const void* ptr);

    /// Walk the large allocator's block list and report the first
    /// inconsistency.  A no-op unless the heap debug canary is enabled.
    void debug_audit(const char* where);

    /// Allocate `bytes` (16-byte aligned) or say why not: enomem when the
    /// heap cannot satisfy the request (including before init() ran),
    /// einval for a zero size. The optional-returning shape is the point —
    /// an allocation failure is the caller's to handle, not a kernel panic.
    optional<u8*> alloc(usz bytes);

    /// Like alloc(), but zeroes the payload.
    optional<u8*> alloc_zeroed(usz bytes);

    /// Release a payload from alloc()/alloc_zeroed(). Pointers outside the
    /// region and double frees are ignored rather than corrupting the heap.
    void free(void* ptr);

    /// Payload bytes currently handed out to callers (excludes headers).
    usz used();

    /// Payload bytes the region can ever hand out (excludes one header).
    usz capacity();
} // namespace astia::mm::heap
