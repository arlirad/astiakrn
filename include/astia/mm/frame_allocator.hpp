#pragma once

#include <astia/common.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/mm/memory_map.hpp>

namespace astia::mm {
    using frame_access_fn   = void* (*) (u64 physical);
    using frame_physical_fn = u64 (*)(const void* virtual_address);

    /// Modifiers for frame_allocator::alloc().
    enum class frame_flags : u32 {
        none = 0,

        /// Require the frames to be physically contiguous. Multi-frame
        /// allocations are always contiguous (there is no way to describe a
        /// scattered result), so this is mostly for the single-frame case.
        contiguous = 1u << 0,

        /// Zero the returned frames before handing them back. Requires the
        /// frames to be reachable through the kernel's current page map.
        zeroed = 1u << 1,
    };

    constexpr frame_flags operator|(frame_flags a, frame_flags b) {
        return static_cast<frame_flags>(static_cast<u32>(a) | static_cast<u32>(b));
    }

    constexpr bool has_flag(frame_flags value, frame_flags bit) {
        return (static_cast<u32>(value) & static_cast<u32>(bit)) != 0;
    }

    /// Physical frame (4 KiB page) allocator.
    ///
    /// Frames are tracked with one bitmap sized from the usable memory in a
    /// memory_map. This first cut serialises every operation with a single
    /// global spinlock; the interface is shaped so a per-CPU magazine can
    /// later sit in front of it without changing callers.
    class frame_allocator {
        public:
        static constexpr usz frame_size = page_size;

        static constexpr u64 invalid_frame = ~u64{0};

        static constexpr u64 no_physical_limit = ~u64{0};

        enum class init_error : u8 {
            none,
            no_usable_memory,
            no_bitmap_span,
        };

        /// Outcome of init(). init() is one-shot: on a fresh allocator a
        /// failure leaves `initialized()` false and publishes nothing. Calling
        /// init() again on a published allocator and failing leaves the
        /// previous state intact; a successful re-init replaces it.
        /// `usable_end` and `bitmap_bytes` describe the placement decision
        /// that failed; `dropped_regions` counts usable map regions that held
        /// no whole frame and were therefore skipped.
        struct init_result {
            init_error error           = init_error::none;
            u64        usable_end      = 0;
            u64        bitmap_bytes    = 0;
            usz        dropped_regions = 0;

            bool ok() const {
                return error == init_error::none;
            }
        };

        static const char* init_error_text(init_error error);

        /// Build the allocator from a memory map. Frames for the kernel
        /// image, the first MiB (firmware/BDA/EBDA/PVH option ROM) and the
        /// bitmap itself are reserved.
        init_result init(const memory_map& map);

        /// Build the allocator while keeping the ranges in `reserved` out of
        /// the bitmap's way and out of allocation. Used when the loader hands
        /// over boot data (initrd, modules, framebuffer) that lives in usable
        /// RAM but must survive: the bitmap is placed in memory that is free
        /// according to both the map and these ranges, so writing it can never
        /// clobber them. The ranges are marked used as part of init, before
        /// any frame can be allocated. Entry types are ignored.
        init_result init(const memory_map& map, const memory_map& reserved);

        void reserve(u64 physical, u64 size);

        /// Allocate `count` contiguous frames below `physical_limit` (the
        /// first byte past the returned range must be at or below it).
        /// Returns the physical address of the first frame, or invalid_frame
        /// on failure.
        u64 alloc(usz count = 1, frame_flags flags = frame_flags::none,
                  u64 physical_limit = no_physical_limit);

        void configure_access(frame_access_fn   access,
                              frame_physical_fn physical = nullptr);

        /// Kernel virtual address for direct access to a physical frame.
        /// Identity before paging; the direct map afterwards.  Used to
        /// touch frames that are allocated but not yet mapped into any
        /// active address space (e.g. building a child's startup stack
        /// before its page map is ever activated).
        void* to_virt(u64 physical) const {
            return _access == nullptr
                       ? reinterpret_cast<void*>(static_cast<usz>(physical))
                       : _access(physical);
        }

        /// Physical address for a pointer previously returned by to_virt().
        /// The inverse of to_virt(); identity when no access hook is set.
        u64 to_phys(const void* address) const {
            return _physical == nullptr ? reinterpret_cast<u64>(address)
                                        : _physical(address);
        }

        /// Release `count` frames starting at physical address `frame`.
        void release(u64 frame, usz count = 1);

        /// Release every whole frame contained in [base, base + size) to the
        /// free pool.  A partial frame at either end stays allocated: the
        /// caller only owns the part of it covered by the range.
        void release_range(u64 base, u64 size);

        bool initialized() const {
            return _ready;
        }

        usz total_frames() const {
            return _frame_count;
        }

        usz available_frames() const {
            return _free_count;
        }

        /// Physical address of the backing bitmap, or 0 before init().
        u64 bitmap_physical() const {
            return _bitmap_physical;
        }

        private:
        bool is_used(usz index) const;
        void set_used(usz index, bool used);
        void mark_range(u64 base, u64 size, bool used);

        core::spinlock    _lock{};
        u64*              _bitmap          = nullptr;
        u64               _bitmap_physical = 0;
        frame_access_fn   _access          = nullptr;
        frame_physical_fn _physical        = nullptr;
        usz               _words           = 0;
        usz               _frame_count     = 0;
        usz               _free_count      = 0;
        bool              _ready           = false;
    };

    /// The kernel's single physical frame allocator.
    frame_allocator& kernel_frames();
} // namespace astia::mm
