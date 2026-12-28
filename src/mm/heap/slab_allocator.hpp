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
        /// Maps one slab page when the arena is not backed up front.  Null
        /// means the arena was mapped during heap init.
        using page_mapper = bool (*)(u64 virt, u64 phys);

        void reset();
        void initialize(u8* base, usz bytes, page_mapper mapper = nullptr);

        bool contains(const void* ptr) const {
            const usz base = _base.load(astia::memory_order::acquire);

            if (base == 0 || ptr == nullptr)
                return false;

            const usz address = reinterpret_cast<usz>(ptr);

            return address >= base && address < _end.load(astia::memory_order::acquire);
        }

        bool alloc(usz bytes, u8*& out);
        void free(void* ptr);
        usz  used();

        private:
        u32   class_index_for(usz bytes) const;
        u8*   object(slab* s, u32 index) const;
        void  initialize_slab(slab* s, u32 class_index);
        slab* carve(u32 class_index, u32& generation);
        void  push_partial(class_state& cls, slab* s);
        slab* pop_partial(class_state& cls);
        bool  try_alloc(slab* s, u8*& out);

        class_state _classes[small_class_count];
        // The arena window is published by initialize()/reset() from process
        // context and read by carve()/contains() from any context, so the
        // fields are atomic and a generation counter invalidates a carve that
        // raced a reset.
        atomic<u32> _generation{0};
        atomic<usz> _base{0};
        atomic<usz> _end{0};
        page_mapper _mapper = nullptr;
        atomic<usz> _cursor{0};
    };

#if defined(ASTIA_HOST_TEST)
    /// Test hook: runs after carve() and before the class-lock publication,
    /// so a test can inject a reset() at exactly that interleaving.
    inline void (*slab_carve_test_hook)() = nullptr;
#endif
} // namespace astia::mm::heap::detail
