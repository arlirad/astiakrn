#pragma once

#include <astia/arch/spinlock_guard.hpp>
#include <astia/common.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/optional.hpp>

#include "internal.hpp"

namespace astia::mm::heap::detail {
    /// First-fit large-block allocator.  Small objects live in slabs; this
    /// path serves requests above the largest class and the rare fallback when
    /// the slab arena is exhausted.  Allocation walks only free blocks, and a
    /// magic header before each payload makes free O(1); the physical
    /// prev/next links still drive coalescing.
    class large_allocator {
        public:
        void reset();
        void initialize(u8* base, usz bytes);

        /// Append [base, base + bytes) to the managed window.  Must be the
        /// exact end of the current window and already mapped by the caller.
        bool grow(u8* base, usz bytes);

        [[gnu::flatten]] optional<u8*> alloc(usz bytes);
        [[gnu::flatten]] void          free(void* ptr);

        usz used() const;
        usz capacity() const;

        /// Walk the block list and report the first inconsistency through
        /// report_fatal.  Cheap enough for debug builds only.
        void audit(const char* where) const;

        private:
        [[gnu::always_inline]] inline void split(block* b, usz need);
        [[gnu::always_inline]] inline void free_insert(block* b);
        [[gnu::always_inline]] inline void free_remove(block* b);

        [[noreturn]] inline void corrupt(arch::interrupt_spinlock_guard& guard,
                                         const char* where, const block* b,
                                         const char* reason);

        [[gnu::always_inline]] inline void
        validate_block(arch::interrupt_spinlock_guard& guard, const window& w,
                       const char* where, const block* b, bool adjacency);

        [[gnu::always_inline]] inline void coalesce(arch::interrupt_spinlock_guard& guard,
                                                    const window& w, block* b);

        mutable core::spinlock _lock;
        block*                 _head  = nullptr;
        block*                 _free  = nullptr;
        u8*                    _base  = nullptr;
        usz                    _bytes = 0;
        usz                    _used  = 0;
    };
} // namespace astia::mm::heap::detail
