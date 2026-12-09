#pragma once

#include <astia/atomic.hpp>
#include <astia/common.hpp>
#include <astia/mm/frame_allocator.hpp>
#include <astia/mm/memory_map.hpp>

namespace astia::mm {
    /// Lock-free buddy physical frame allocator (prototype).
    ///
    /// Free blocks are power-of-two aligned frame runs, tracked by one bitmap
    /// per order.  A block's bit is the merge authority: a thread claims a
    /// free block (or a buddy to merge with) by clearing its bit with an
    /// atomic fetch-and, and publishes a block by setting it with an atomic
    /// fetch-or.  No thread ever holds a block that another thread can also
    /// claim, so there is no lock and no free-list node to reclaim.
    ///
    /// Every order keeps a per-zone rover hint, so a scan starts where the
    /// previous allocation left off instead of rescanning from zero.
    ///
    /// Coalescing is lazy: release only publishes the block, and a
    /// bottom-up compact pass merges pairs when an allocation cannot be
    /// satisfied otherwise.  Eager merging makes 1-frame churn pathological
    /// (each free merges to the top order and each alloc splits all the way
    /// back), while lazy merging keeps the churn path to one bitmap bit in
    /// each direction.
    ///
    /// alloc() and release() take no lock and mask no interrupts, so they are
    /// safe from IRQ context.  init(), reserve() and configure_access() must
    /// not run concurrently with them.
    class buddy_frame_allocator {
        public:
        static constexpr usz frame_size        = page_size;
        static constexpr u64 invalid_frame     = ~u64{0};
        static constexpr u64 no_physical_limit = ~u64{0};

        enum class init_error : u8 {
            none,
            no_usable_memory,
            no_metadata_span,
        };

        /// Same contract as frame_allocator::init_result, except that
        /// `metadata_bytes` describes the per-order bitmaps plus the rover
        /// hints instead of one bitmap.
        struct init_result {
            init_error error           = init_error::none;
            u64        usable_end      = 0;
            u64        metadata_bytes  = 0;
            usz        dropped_regions = 0;

            bool ok() const {
                return error == init_error::none;
            }
        };

        static const char* init_error_text(init_error error);

        init_result init(const memory_map& map);
        init_result init(const memory_map& map, const memory_map& reserved);

        /// Take `count` contiguous frames below `physical_limit` (first byte
        /// past the returned range).  Returns the first frame address or
        /// invalid_frame.  `contiguous` is implied: every result is one buddy
        /// block.  `zeroed` clears the frames before returning them.
        u64 alloc(usz count = 1, frame_flags flags = frame_flags::none,
                  u64 physical_limit = no_physical_limit);

        void release(u64 frame, usz count = 1);
        void release_range(u64 base, u64 size);

        /// Remove [physical, physical + size) from the free pool.  Boot-time
        /// only: it is not safe against concurrent alloc()/release().
        void reserve(u64 physical, u64 size);

        void configure_access(frame_access_fn   access,
                              frame_physical_fn physical = nullptr);

        void* to_virt(u64 physical) const {
            return _access == nullptr
                       ? reinterpret_cast<void*>(static_cast<usz>(physical))
                       : _access(physical);
        }

        u64 to_phys(const void* address) const {
            return _physical == nullptr ? reinterpret_cast<u64>(address)
                                        : _physical(address);
        }

        bool initialized() const {
            return _ready;
        }

        usz total_frames() const {
            return _frame_count;
        }

        usz available_frames() const;

        /// Physical address of the metadata blob (rover hints, then bitmaps).
        u64 metadata_physical() const {
            return _metadata_physical;
        }

        usz metadata_size() const {
            return _metadata_bytes;
        }

        private:
        /// Orders above this are never managed: a zone is 4 GiB, so the
        /// largest block is 4 GiB.
        static constexpr unsigned zone_order  = 20;
        static constexpr unsigned max_orders  = zone_order + 1;
        static constexpr unsigned alloc_tries = 4;

        usz  block_count(unsigned order) const;
        u64& hint_cell(usz zone, unsigned order) const;
        u64& bit_word(unsigned order, u64 block_index) const;
        u64  bit_mask(u64 block_index) const;

        /// Claim block `block` at `order` if it is free (bit 1 -> 0).
        bool claim_block(unsigned order, u64 block);

        /// Mark block `block` at `order` free (bit 0 -> 1).
        void publish_block(unsigned order, u64 block);

        /// The same two operations addressed by the block's first frame.
        bool claim(unsigned order, u64 frame) {
            return claim_block(order, frame >> order);
        }

        void publish(unsigned order, u64 frame) {
            publish_block(order, frame >> order);
        }

        /// Find and claim a free block of `order` inside `zone`, below
        /// `frame_limit` (exclusive, in frames).
        u64 scan_claim(unsigned order, usz zone, u64 frame_limit);

        u64  alloc_order(unsigned order, usz zone, u64 frame_limit);
        u64  trim_tail(u64 frame, unsigned order, usz count);
        bool coalesce(unsigned order, usz zone, u64 frame_limit);
        bool compact(usz zone, u64 frame_limit);
        void free_frames(u64 frame, usz count);
        void carve(u64 block, unsigned order, u64 first, u64 last);

        frame_access_fn   _access            = nullptr;
        frame_physical_fn _physical          = nullptr;
        u64*              _metadata          = nullptr;
        u64               _metadata_physical = 0;
        u64*              _hints             = nullptr;
        u64*              _bits[max_orders]{};
        usz               _words[max_orders]{};
        usz               _metadata_bytes = 0;
        usz               _frame_count    = 0;
        usz               _zone_count     = 0;
        unsigned          _max_order      = 0;
        atomic<u64>       _free_count{0};
        bool              _ready = false;
    };
} // namespace astia::mm
