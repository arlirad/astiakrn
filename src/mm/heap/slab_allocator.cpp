#include "slab_allocator.hpp"

#include <astia/arch/spinlock_guard.hpp>
#include <astia/atomic.hpp>
#include <astia/bit.hpp>
#include <astia/memory.hpp>
#include <astia/mm/frame/allocator.hpp>

namespace astia::mm::heap::detail {
    void slab_allocator::reset() {
        _base.store(0, astia::memory_order::relaxed);
        _end.store(0, astia::memory_order::relaxed);

        _mapper  = nullptr;

        _cursor.store(0, astia::memory_order::relaxed);
        _generation.fetch_add(1, astia::memory_order::acq_rel);

        for (auto& cls : _classes) {
            // current is read lock-free through atomic_ref on the hot path,
            // so the reset must store it atomically too.
            astia::atomic_ref<slab*>(cls.current)
                .store(nullptr, astia::memory_order::release);

            // The partial/all lists are only touched under the class lock.
            arch::interrupt_spinlock_guard guard(cls.lock);

            cls.partial = nullptr;
            cls.all     = nullptr;
        }
    }

    void slab_allocator::initialize(u8* base, usz bytes, page_mapper mapper) {
        const usz start = reinterpret_cast<usz>(base);

        _mapper      = mapper;

        _base.store(start, astia::memory_order::relaxed);
        _end.store(start == 0 ? 0 : start + bytes, astia::memory_order::relaxed);
        _cursor.store(start, astia::memory_order::relaxed);
        _generation.fetch_add(1, astia::memory_order::acq_rel);

        const usz object_offset = align_up(sizeof(slab), slab_object_align);

        for (u32 i = 0; i < small_class_count; ++i) {
            auto& cls = _classes[i];

            // The geometry depends only on compile-time sizes: write it once.
            // Rewriting it on a re-initialize would race initialize_slab()
            // running in another thread after a concurrent reset().
            if (cls.object_size == 0) {
                cls.object_size   = small_class_sizes[i];
                cls.object_offset = static_cast<u32>(object_offset);
                cls.object_count =
                    static_cast<u16>((slab_bytes - object_offset) / cls.object_size);
            }
        }
    }

    u32 slab_allocator::class_index_for(usz bytes) const {
        if (bytes == 0 || bytes > max_small_bytes)
            return small_class_count;

        return class_by_bucket.values[(bytes - 1) / slab_object_align];
    }

    u8* slab_allocator::object(slab* s, u32 index) const {
        const auto& cls = _classes[s->class_index];

        return reinterpret_cast<u8*>(s) + cls.object_offset + index * cls.object_size;
    }

    void slab_allocator::initialize_slab(slab* s, u32 class_index) {
        fill_zero(s, sizeof(slab));

        auto& cls = _classes[class_index];

        s->magic       = slab_magic_value;
        s->class_index = static_cast<u8>(class_index);
        s->capacity =
            static_cast<u16>((slab_bytes - cls.object_offset) / cls.object_size);
        s->bitmap_words =
            static_cast<u16>((s->capacity + slab_bits_per_word - 1) / slab_bits_per_word);
        s->free_count = s->capacity;
        s->cursor     = 0;

        // Bits past `capacity` are permanently allocated: ctz must never
        // return a slot that does not exist.
        if ((s->capacity % slab_bits_per_word) != 0) {
            const u32 valid = s->capacity % slab_bits_per_word;

            s->bitmap[s->bitmap_words - 1] = ~((static_cast<usz>(1) << valid) - 1);
        }
    }

    slab* slab_allocator::carve(u32 class_index, u32& generation_out) {
        const u32 generation = _generation.load(astia::memory_order::acquire);
        const usz base       = _base.load(astia::memory_order::acquire);

        generation_out = generation;

        if (base == 0)
            return nullptr;

        // Bump the arena without the class lock.  The caller publishes the
        // slab once it decides to keep it, so zeroing 64 KiB does not stretch
        // the critical section that protects the class lists.
        const usz start = _cursor.fetch_add(slab_bytes, astia::memory_order::acq_rel);
        const usz end   = _end.load(astia::memory_order::acquire);

        // A reset() interleaved with the bump invalidates the window: reject
        // it by generation, and never initialize a slab below the base.
        if (_generation.load(astia::memory_order::acquire) != generation || end == 0 ||
            start < base || start > end || end - start < slab_bytes)
            return nullptr;

        auto* s = reinterpret_cast<slab*>(start);

        // Lazy arena: take the slab's frames now and install them as leaves.
        // A failure leaks the pages mapped so far; the slab is never handed
        // out, and heap exhaustion at this point is a boot-time condition.
#ifndef ASTIA_HOST_TEST
        if (_mapper != nullptr) {
            for (usz offset = 0; offset < slab_bytes; offset += page_size) {
                const u64 frame = kernel_frames().alloc(1, frame_flags::zeroed);

                if (frame == allocator::invalid_frame || !_mapper(start + offset, frame))
                    return nullptr;
            }
        }
#endif

        initialize_slab(s, class_index);

        return s;
    }

    void slab_allocator::push_partial(class_state& cls, slab* s) {
        if (astia::atomic_ref<u8>(s->on_partial).load(astia::memory_order::relaxed) != 0)
            return;

        s->next_partial = cls.partial;
        cls.partial     = s;

        astia::atomic_ref<u8>(s->on_partial).store(1, astia::memory_order::release);
    }

    slab* slab_allocator::pop_partial(class_state& cls) {
        while (cls.partial != nullptr) {
            slab* s = cls.partial;

            cls.partial     = s->next_partial;
            s->next_partial = nullptr;

            astia::atomic_ref<u8>(s->on_partial).store(0, astia::memory_order::relaxed);

            if (astia::atomic_ref<u32>(s->free_count)
                    .load(astia::memory_order::acquire) != 0)
                return s;
        }

        return nullptr;
    }

    bool slab_allocator::try_alloc(slab* s, u8*& out) {
        if (s == nullptr)
            return false;

        if (astia::atomic_ref<u32>(s->free_count).load(astia::memory_order::acquire) == 0)
            return false;

        const u32 words = s->bitmap_words;
        if (words == 0)
            return false;

        const u32 start =
            astia::atomic_ref<u32>(s->cursor).fetch_add(1, astia::memory_order::relaxed) %
            words;

        for (u32 n = 0; n < words; ++n) {
            u32 word = start + n;
            if (word >= words)
                word -= words;

            while (true) {
                usz bits = astia::atomic_ref<usz>(s->bitmap[word])
                               .load(astia::memory_order::acquire);

                const usz free_bits = ~bits;

                if (free_bits == 0)
                    break;

                const u32 bit  = static_cast<u32>(astia::bit::countr_zero(free_bits));
                const usz next = bits | (static_cast<usz>(1) << bit);

                if (!astia::atomic_ref<usz>(s->bitmap[word])
                         .compare_exchange_weak(bits, next, astia::memory_order::acq_rel,
                                                astia::memory_order::acquire))
                    continue;

                (void) astia::atomic_ref<u32>(s->free_count)
                    .fetch_sub(1, astia::memory_order::acq_rel);

                out = object(s, word * slab_bits_per_word + bit);

                return true;
            }
        }

        return false;
    }

    bool slab_allocator::alloc(usz bytes, u8*& out) {
        if (bytes > max_small_bytes)
            return false;

        const u32 class_index = class_index_for(bytes);
        if (class_index >= small_class_count)
            return false;

        auto& cls = _classes[class_index];

        while (true) {
            slab* s =
                astia::atomic_ref<slab*>(cls.current).load(astia::memory_order::acquire);

            if (try_alloc(s, out))
                return true;

            {
                arch::interrupt_spinlock_guard guard(cls.lock);

                if (astia::atomic_ref<slab*>(cls.current)
                        .load(astia::memory_order::acquire) != s)
                    continue;

                if (s != nullptr && astia::atomic_ref<u32>(s->free_count)
                                            .load(astia::memory_order::acquire) != 0)
                    push_partial(cls, s);

                slab* next = pop_partial(cls);
                if (next != nullptr) {
                    astia::atomic_ref<slab*>(cls.current)
                        .store(next, astia::memory_order::release);

                    continue;
                }
            }

            // Carve outside the class lock: the arena bump is atomic and the
            // zeroing is local to the new slab, so it must not stretch the
            // critical section that protects the class lists.
            u32 carve_generation = 0;

            slab* fresh = carve(class_index, carve_generation);

#if defined(ASTIA_HOST_TEST)
            if (slab_carve_test_hook != nullptr)
                slab_carve_test_hook();
#endif

            {
                arch::interrupt_spinlock_guard guard(cls.lock);

                // A reset() after the carve invalidates the window: never
                // publish a slab carved from it (that slice is lost until
                // the next reset).
                if (_generation.load(astia::memory_order::acquire) != carve_generation)
                    return false;

                if (astia::atomic_ref<slab*>(cls.current)
                        .load(astia::memory_order::acquire) != s) {
                    if (fresh != nullptr)
                        push_partial(cls, fresh);

                    continue;
                }

                slab* next = fresh;
                if (next == nullptr) {
                    next = pop_partial(cls);
                }
                else {
                    next->next_all = cls.all;
                    cls.all        = next;
                }

                if (next == nullptr)
                    return false;

                astia::atomic_ref<slab*>(cls.current)
                    .store(next, astia::memory_order::release);
            }
        }
    }

    void slab_allocator::free(void* ptr) {
        const usz address = reinterpret_cast<usz>(ptr);

        const usz base = _base.load(astia::memory_order::acquire);

        if (base == 0 || address < base ||
            address >= _end.load(astia::memory_order::acquire))
            return;

        auto* s = reinterpret_cast<slab*>(address & ~(slab_bytes - 1));

        if (s->magic != slab_magic_value)
            return;

        const u32 class_index = s->class_index;
        if (class_index >= small_class_count)
            return;

        auto& cls = _classes[class_index];

        const usz objects = reinterpret_cast<usz>(s) + cls.object_offset;

        if (address < objects)
            return;

        const usz offset = address - objects;

        if ((offset % cls.object_size) != 0)
            return;

        const u32 index = static_cast<u32>(offset / cls.object_size);

        if (index >= s->capacity)
            return;

        const u32 word = index / slab_bits_per_word;
        const u32 bit  = index % slab_bits_per_word;
        const usz mask = static_cast<usz>(1) << bit;

        if ((astia::atomic_ref<usz>(s->bitmap[word]).load(astia::memory_order::acquire) &
             mask) == 0)
            return; // double free

        // Increment before clearing: free_count never drops below the number
        // of free bits, so an allocator cannot underflow it.
        (void) astia::atomic_ref<u32>(s->free_count)
            .fetch_add(1, astia::memory_order::acq_rel);

        const usz cleared = astia::atomic_ref<usz>(s->bitmap[word])
                                .fetch_and(~mask, astia::memory_order::acq_rel);

        if ((cleared & mask) == 0) {
            (void) astia::atomic_ref<u32>(s->free_count)
                .fetch_sub(1, astia::memory_order::acq_rel);

            return; // raced with another free
        }

        if (astia::atomic_ref<slab*>(cls.current).load(astia::memory_order::acquire) == s)
            return; // current slab already serves this class

        if (astia::atomic_ref<u8>(s->on_partial).load(astia::memory_order::relaxed) != 0)
            return;

        arch::interrupt_spinlock_guard guard(cls.lock);

        if (astia::atomic_ref<slab*>(cls.current).load(astia::memory_order::acquire) == s)
            return;

        if (astia::atomic_ref<u8>(s->on_partial).load(astia::memory_order::relaxed) == 0)
            push_partial(cls, s);
    }

    usz slab_allocator::used() {
        usz total = 0;

        for (auto& cls : _classes) {
            arch::interrupt_spinlock_guard guard(cls.lock);

            for (slab* s = cls.all; s != nullptr; s = s->next_all) {
                u32 allocated = 0;

                for (u32 word = 0; word < s->bitmap_words; ++word) {
                    usz bits = astia::atomic_ref<usz>(s->bitmap[word])
                                   .load(astia::memory_order::acquire);

                    if (word + 1 == s->bitmap_words &&
                        (s->capacity % slab_bits_per_word) != 0)
                        bits &=
                            (static_cast<usz>(1) << (s->capacity % slab_bits_per_word)) -
                            1;

                    allocated += astia::bit::popcount(bits);
                }

                total += static_cast<usz>(allocated) * cls.object_size;
            }
        }

        return total;
    }
} // namespace astia::mm::heap::detail
