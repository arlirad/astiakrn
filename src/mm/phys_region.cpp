#include <astia/arch/spinlock_guard.hpp>
#include <astia/atomic.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>
#include <astia/mm/kernel_mapping.hpp>
#include <astia/mm/phys_region.hpp>
#include <astia/mm/phys_window.hpp>

namespace astia::mm {
    namespace {
        constexpr u16 max_page_mappings = ~u16{0};
    } // namespace

    bool phys_region::initialize(u64 base, usz pages, bool lazy) {
        if (!extent_fits(base, pages) || pages > (~usz{0}) / sizeof(u16))
            return false;

        shptr<phys_region_identity> identity(new phys_region_identity{});

        if (!identity)
            return false;

        auto storage = heap::alloc(pages * sizeof(u16));
        if (!storage)
            return false;

        auto destinations = heap::alloc(pages * sizeof(u16));
        if (!destinations) {
            heap::free(storage.value);

            return false;
        }

        void* page_bases = nullptr;

        if (lazy) {
            if (pages > (~usz{0}) / sizeof(u64)) {
                heap::free(destinations.value);
                heap::free(storage.value);

                return false;
            }

            auto bases = heap::alloc(pages * sizeof(u64));
            if (!bases) {
                heap::free(destinations.value);
                heap::free(storage.value);

                return false;
            }

            page_bases = bases.value;
        }

        _base       = base;
        _pages      = pages;
        _identity   = static_cast<shptr<phys_region_identity>&&>(identity);
        _page_refs  = static_cast<u16*>(static_cast<void*>(storage.value));
        _dest_refs  = static_cast<u16*>(static_cast<void*>(destinations.value));
        _page_bases = static_cast<u64*>(page_bases);

        // A freshly-created/adopted region carries its initial
        // mapping reference.  This preserves the existing ownership
        // contract: the creator transfers that reference to its VMA.
        for (usz i = 0; i < pages; ++i) {
            _page_refs[i] = 1;
            _dest_refs[i] = 0;

            if (_page_bases != nullptr)
                _page_bases[i] = allocator::invalid_frame;
        }

        return true;
    }

    phys_region* phys_region::create(usz page_count, bool zero) {
        if (page_count == 0)
            return nullptr;

        const u64 base = kernel_frames().alloc(page_count, zero ? frame_flags::zeroed
                                                                : frame_flags::none);

        if (base == allocator::invalid_frame)
            return nullptr;

        auto* region = new phys_region{};

        if (region == nullptr || !region->initialize(base, page_count)) {
            if (region != nullptr)
                delete region;

            kernel_frames().release(base, page_count);

            return nullptr;
        }

        return region;
    }

    phys_region* phys_region::create_lazy(usz page_count) {
        if (page_count == 0)
            return nullptr;

        auto* region = new phys_region{};

        if (region == nullptr || !region->initialize(0, page_count, true)) {
            delete region;

            return nullptr;
        }

        return region;
    }

    phys_region* phys_region::adopt(u64 base, usz page_count) {
        if (base == 0 || (base % frame_size) != 0 || page_count == 0 ||
            !extent_fits(base, page_count))
            return nullptr;

        auto* region = new phys_region{};

        if (region == nullptr || !region->initialize(base, page_count)) {
            delete region;

            return nullptr;
        }

        return region;
    }

    phys_region* phys_region::map_external(u64 base, usz page_count) {
        auto* region = adopt(base, page_count);
        if (region != nullptr)
            region->_external = true;

        return region;
    }

    bool phys_region::retain_mapping(usz first, usz count) {
        if (count == 0)
            return true;

        if (first >= _pages || count > _pages - first || _page_refs == nullptr)
            return false;

        usz changed = 0;

        for (; changed < count; ++changed) {
            u16* slot = &_page_refs[first + changed];

            u16 old = astia::atomic_ref<u16>(*slot).load(astia::memory_order::acquire);

            while (true) {
                if (old == 0 || old == max_page_mappings) {
                    for (usz rollback = 0; rollback < changed; ++rollback) {
                        u16* prior = &_page_refs[first + rollback];

                        astia::atomic_ref<u16>(*prior).fetch_sub(
                            u16{1}, astia::memory_order::acq_rel);
                    }

                    return false;
                }

                const u16 next = static_cast<u16>(old + 1);

                if (astia::atomic_ref<u16>(*slot).compare_exchange_strong(
                        old, next, astia::memory_order::acq_rel,
                        astia::memory_order::acquire))
                    break;
            }
        }

        return true;
    }

    bool phys_region::unmap_range(usz first, usz count) {
        if (count == 0)
            return true;

        if (first >= _pages || count > _pages - first || _page_refs == nullptr)
            return false;

        for (usz i = 0; i < count; ++i) {
            u16* slot = &_page_refs[first + i];

            u16 old = astia::atomic_ref<u16>(*slot).load(astia::memory_order::acquire);

            while (true) {
                // A page may already be zero when a caller is releasing
                // an old full-range reference after CoW moved its page
                // into a one-page child.  That is an idempotent release.
                if (old == 0)
                    break;

                const u16 next = static_cast<u16>(old - 1);

                if (astia::atomic_ref<u16>(*slot).compare_exchange_strong(
                        old, next, astia::memory_order::acq_rel,
                        astia::memory_order::acquire)) {
                    if (old == 1) {
                        const u64 frame = page_base(first + i);

                        if (frame != allocator::invalid_frame) {
                            if (_page_bases != nullptr)
                                astia::atomic_ref<u64>(_page_bases[first + i])
                                    .store(allocator::invalid_frame,
                                           astia::memory_order::release);

                            if (!_external)
                                kernel_frames().release(frame);
                        }
                    }

                    break;
                }
            }
        }

        return true;
    }

    bool phys_region::share_range(usz first, usz count) {
        if (count == 0 || first >= _pages || count > _pages - first)
            return false;

        {
            arch::interrupt_spinlock_guard guard(_lock);

            if (_refs == ~u32{0})
                return false;

            ++_refs;
        }

        if (!retain_mapping(first, count)) {
            arch::interrupt_spinlock_guard guard(_lock);

            --_refs;

            return false;
        }

        return true;
    }

    bool phys_region::addref() {
        // Legacy full-range sharing API.  New VMA code uses share_range()
        // so partial file mappings do not charge unrelated pages.
        return share_range(0, _pages);
    }

    bool phys_region::retain_ref() {
        arch::interrupt_spinlock_guard guard(_lock);

        if (_refs == ~u32{0})
            return false;

        ++_refs;

        return true;
    }

    u32 phys_region::references() {
        arch::interrupt_spinlock_guard guard(_lock);

        return _refs;
    }

    bool phys_region::map_page(phys_window& window, usz index) const {
        if (_external)
            return false;

        const u64 frame = page_base(index);

        if (frame == allocator::invalid_frame)
            return false;

        return window.valid() ? window.remap(0, frame) : window.map(frame, frame_size);
    }

    bool phys_region::map_page(kernel_mapping& mapping, usz index) const {
        if (_external)
            return false;

        const u64 frame = page_base(index);

        if (frame == allocator::invalid_frame)
            return false;

        return mapping.valid() ? mapping.remap_exclusive(0, frame)
                               : mapping.map_exclusive(frame, frame_size);
    }

    u64 phys_region::page_base(usz index) const {
        if (index >= _pages || !extent_fits(_base, index))
            return allocator::invalid_frame;

        if (_page_bases != nullptr)
            return astia::atomic_ref<u64>(_page_bases[index])
                .load(astia::memory_order::acquire);

        return _base + index * frame_size;
    }

    bool phys_region::ensure_page(usz index, bool zero, bool* created) {
        if (created != nullptr)
            *created = false;

        if (index >= _pages)
            return false;

        if (_page_bases == nullptr)
            return page_base(index) != allocator::invalid_frame;

        arch::interrupt_spinlock_guard guard(_lock);

        if (_page_bases[index] != allocator::invalid_frame)
            return true;

        const u64 frame =
            kernel_frames().alloc(1, zero ? frame_flags::zeroed : frame_flags::none);

        if (frame == allocator::invalid_frame)
            return false;

        _page_bases[index] = frame;

        if (created != nullptr)
            *created = true;

        return true;
    }

    void phys_region::release_ref() {
        child*       orphans = nullptr;
        phys_region* parent  = nullptr;

        {
            arch::interrupt_spinlock_guard guard(_lock);

            if (_refs == 0)
                return;

            if (_refs > 1) {
                --_refs;

                return;
            }

            _refs     = 0;
            orphans   = _children;
            _children = nullptr;
            parent    = _parent;
            _parent   = nullptr;
        }

        while (orphans != nullptr) {
            child* node = orphans;

            orphans = node->next;

            node->region->detach_parent(this);
            heap::free(node);
        }

        if (parent != nullptr)
            parent->unlink_child(this);

        // Any still-live pages are owned by this last allocation
        // reference.  Normally their mapping counters are already zero;
        // releasing here is the defensive final cleanup.
        for (usz i = 0; i < _pages; ++i) {
            u16 old = astia::atomic_ref<u16>(_page_refs[i])
                          .exchange(u16{0}, astia::memory_order::acq_rel);
            if (old != 0) {
                const u64 frame = page_base(i);

                if (frame != allocator::invalid_frame) {
                    if (_page_bases != nullptr)
                        astia::atomic_ref<u64>(_page_bases[i])
                            .store(allocator::invalid_frame,
                                   astia::memory_order::release);

                    if (!_external)
                        kernel_frames().release(frame);
                }
            }
        }

        heap::free(_dest_refs);

        _dest_refs = nullptr;

        heap::free(_page_bases);

        _page_bases = nullptr;

        heap::free(_page_refs);

        _identity = {};

        delete this;
    }

    bool phys_region::release_range(usz first, usz count) {
        if (!unmap_range(first, count))
            return false;

        release_ref();

        return true;
    }

    void phys_region::release() {
        // Legacy full-range release.  VMA teardown uses unmap_range for
        // every surviving sibling and then release_ref() once.
        (void) unmap_range(0, _pages);
        release_ref();
    }

    void phys_region::unlink_child(phys_region* target) {
        child* dead = nullptr;

        {
            arch::interrupt_spinlock_guard guard(_lock);
            child**                        link = &_children;

            while (*link != nullptr) {
                if ((*link)->region == target) {
                    dead  = *link;
                    *link = dead->next;

                    break;
                }

                link = &(*link)->next;
            }
        }

        // Heap operations are external to the region's lock.  In particular,
        // keeping this lock while taking heap::_lock would invert the order
        // against callers that already own heap metadata and then touch a
        // region.
        if (dead != nullptr)
            heap::free(dead);
    }

    void phys_region::detach_parent(const phys_region* expected) {
        arch::interrupt_spinlock_guard guard(_lock);

        if (_parent == expected)
            _parent = nullptr;
    }

    phys_region* phys_region::split_page(usz index) {
        auto* copy = copy_page(index);

        if (copy == nullptr || !unmap_range(index, 1)) {
            if (copy != nullptr)
                copy->release();

            return nullptr;
        }

        return copy;
    }

    phys_region* phys_region::copy_page(usz index) {
        // Keep a temporary atomic page claim while allocation and copying run
        // without _lock.  A concurrent unmap can consume its own claim, but
        // cannot free the source frame until this claim is dropped.
        if (index >= _pages || _page_refs == nullptr || !retain_mapping(index, 1))
            return nullptr;

        auto* copy = create(1, false); // the bytes come over below
        if (copy == nullptr) {
            (void) unmap_range(index, 1);

            return nullptr;
        }

        auto node = heap::alloc(sizeof(child));
        if (!node) {
            (void) unmap_range(index, 1);
            copy->release();

            return nullptr;
        }

        phys_window source_window;
        phys_window target_window;

        const auto* source = map_page(source_window, index)
                                 ? static_cast<const u8*>(source_window.address())
                                 : nullptr;
        auto*       target = copy->map_page(target_window, 0)
                                 ? static_cast<u8*>(target_window.address())
                                 : nullptr;

        if (source == nullptr || target == nullptr) {
            (void) unmap_range(index, 1);
            heap::free(node.value);
            copy->release();

            return nullptr;
        }

        for (usz b = 0; b < frame_size; ++b) {
            target[b] = source[b];
        }

        (void) unmap_range(index, 1);

        auto* list_node = static_cast<child*>(static_cast<void*>(node.value));

        {
            arch::interrupt_spinlock_guard guard(_lock);

            list_node->region      = copy;
            list_node->parent_page = index;
            list_node->next        = _children;
            _children              = list_node;
            copy->_parent          = this;
            copy->_parent_page     = index;
        }

        return copy;
    }

    bool phys_region::uniquely_held(usz index) {
        if (index >= _pages || _page_refs == nullptr)
            return false;

        return astia::atomic_ref<u16>(_page_refs[index])
                   .load(astia::memory_order::acquire) == 1;
    }

    bool phys_region::retain_destination(usz first, usz count) {
        if (count == 0)
            return true;

        if (first >= _pages || count > _pages - first || _dest_refs == nullptr)
            return false;

        usz marked = 0;

        for (; marked < count; ++marked) {
            u16* slot = &_dest_refs[first + marked];

            u16 old = astia::atomic_ref<u16>(*slot).load(astia::memory_order::acquire);

            while (true) {
                if (old == max_page_mappings) {
                    release_destination(first, marked);

                    return false;
                }

                const u16 next = static_cast<u16>(old + 1);

                if (astia::atomic_ref<u16>(*slot).compare_exchange_strong(
                        old, next, astia::memory_order::acq_rel,
                        astia::memory_order::acquire))
                    break;
            }
        }

        return true;
    }

    void phys_region::release_destination(usz first, usz count) {
        if (count == 0 || first >= _pages || count > _pages - first ||
            _dest_refs == nullptr)
            return;

        for (usz i = 0; i < count; ++i) {
            u16* slot = &_dest_refs[first + i];

            u16 old = astia::atomic_ref<u16>(*slot).load(astia::memory_order::acquire);

            while (true) {
                if (old == 0) {
                    break; // an idempotent release, as unmap_range() allows
                }

                const u16 next = static_cast<u16>(old - 1);

                if (astia::atomic_ref<u16>(*slot).compare_exchange_strong(
                        old, next, astia::memory_order::acq_rel,
                        astia::memory_order::acquire))
                    break;
            }
        }
    }

    bool phys_region::destination_pinned(usz index) const {
        if (index >= _pages || _dest_refs == nullptr)
            return false;

        return astia::atomic_ref<u16>(_dest_refs[index])
                   .load(astia::memory_order::acquire) != 0;
    }
} // namespace astia::mm
