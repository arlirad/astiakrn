#pragma once

#include <astia/atomic.hpp>

#include "slab.hpp"

namespace astia::mm::heap::detail {
    /// Slab object allocation is lock-free on the hot path (atomic bitmap
    /// claims).  The class lock only serialises refill lists and publication.
    /// A new slab is carved with an atomic arena bump and zeroed before the
    /// class lock is reacquired, so the new-slab section is not a locked
    /// critical section.
    class slab_allocator {
        public:
        void reset();
        void initialize(u8* base, usz bytes);

        bool contains(const void* ptr) const {
            if (_base == nullptr || ptr == nullptr)
                return false;

            const usz address = reinterpret_cast<usz>(ptr);

            return address >= reinterpret_cast<usz>(_base) &&
                   address < reinterpret_cast<usz>(_end);
        }

        bool alloc(usz bytes, u8*& out);
        void free(void* ptr);
        usz  used();

        private:
        u32   class_index_for(usz bytes) const;
        u8*   object(slab* s, u32 index) const;
        void  initialize_slab(slab* s, u32 class_index);
        slab* carve(u32 class_index);
        void  push_partial(class_state& cls, slab* s);
        slab* pop_partial(class_state& cls);
        bool  try_alloc(slab* s, u8*& out);

        class_state _classes[small_class_count];
        u8*         _base = nullptr;
        u8*         _end  = nullptr;
        atomic<usz> _cursor{0};
    };
} // namespace astia::mm::heap::detail
