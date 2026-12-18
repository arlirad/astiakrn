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

    /// The heap's virtual window size; the arch paging step publishes the
    /// window address (image window, right after the kernel image).
    ///
    /// The window is backed by frames during init(), so this is also the
    /// boot-time physical cost.  It has to hold what used to live in BSS:
    /// sixteen AIO ring slots (~14.8 MiB), the RCU domain (~1.5 MiB) and the
    /// per-CPU resume queues, plus ordinary allocations.  The writable
    /// overlay's node table grows with package installs; it reaches 8 MiB
    /// for the gcc package, so 40 MiB covers that and the file metadata
    /// without taking memory the SMP boot tests need.
    inline constexpr bytes_t region_bytes = 32_mib;

    /// Backing-page size used while wiring up the region.
    inline constexpr usz page_bytes = page_size;

    /// Register the region. The arch paging step calls this before init();
    /// init() then backs `base` page by page through `map`, taking the
    /// frames from the kernel frame allocator.
    void configure(void* base, usz bytes, map_fn map, unmap_fn unmap = nullptr);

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

    /// One large-path allocation, kept for fault diagnostics.
    struct large_alloc_record {
        u64 address      = 0; ///< Payload address handed to the caller.
        u64 requested    = 0; ///< Bytes the caller asked for.
        u64 block_size   = 0; ///< Payload bytes of the block after splitting.
        u64 window_begin = 0; ///< Start of the allocator's heap window.
        u64 window_end   = 0; ///< End of the allocator's heap window.
        u64 header       = 0; ///< Address of the block header.
        u64 next         = 0; ///< Block header's next link at allocation.
        u64 prev         = 0; ///< Block header's prev link at allocation.
    };

    inline constexpr u32 large_alloc_log_capacity = 48;

    /// The most recent large allocations, oldest first; `count` is the total
    /// ever recorded (the buffer keeps the last capacity entries).
    const large_alloc_record* large_alloc_log(u32& count);
} // namespace astia::mm::heap
