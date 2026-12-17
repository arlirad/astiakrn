#include <astia/arch/page_map.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/init.hpp>
#include <astia/memory.hpp>
#include <astia/mm/frame/allocator.hpp>
#include <astia/mm/heap.hpp>

#include "large.hpp"
#include "slab_allocator.hpp"

// One contiguous virtual window, backed by frames at init().  Small requests
// go to size-class slabs; everything larger uses the first-fit large allocator
// below the slab arena.  The window itself is arch-owned: mm only asks the
// mapper to make each page reachable.
namespace astia::mm::heap {
    namespace {
        core::spinlock _lock{};

        u8*      _base     = nullptr;
        usz      _bytes    = 0;
        map_fn   _mapper   = nullptr;
        unmap_fn _unmapper = nullptr;

        // Published to interrupt context: acquire on the reader side pairs
        // with the release stores below, so an IRQ never sees a partially
        // initialised heap.
        astia::atomic<bool> _ready{false};
        astia::atomic<bool> _initializing{false};

        detail::large_allocator _large;
        detail::slab_allocator  _slabs;

        /// Wire the whole region into the page map, one frame at a time. A
        /// failure here means the machine is out of memory; the caller fails
        /// the boot (the already-mapped frames are not worth unwinding).
        bool map_backing(u8* base, usz bytes, map_fn mapper, unmap_fn unmapper) {
            usz mapped = 0;

            for (usz off = 0; off < bytes; off += page_bytes) {
                const u64 frame = kernel_frames().alloc(1, frame_flags::zeroed);

                if (frame == allocator::invalid_frame)
                    break;

                if (!mapper(reinterpret_cast<u64>(base) + off, frame)) {
                    kernel_frames().release(frame, 1);

                    break;
                }

                mapped += page_bytes;
            }

            if (mapped == bytes)
                return true;

            // Unwind what this call installed: a failed boot must not leak
            // the frames it mapped.  Without a hook the heap simply stays
            // unpublished (configure() cleared _ready).
            if (unmapper != nullptr) {
                for (usz off = 0; off < mapped; off += page_bytes) {
                    unmapper(reinterpret_cast<u64>(base) + off);
                }
            }

            return false;
        }
    } // namespace

    void configure(void* base, usz bytes, map_fn map, unmap_fn unmap) {
        arch::interrupt_spinlock_guard guard(_lock);

        if (_initializing.load(astia::memory_order::acquire))
            return;

        // Withdraw the ready flag before touching either allocator: an
        // interrupt handler must see ENOMEM, not a half-reset free list.
        _ready.store(false, astia::memory_order::release);

        _base     = static_cast<u8*>(base);
        _bytes    = bytes;
        _mapper   = map;
        _unmapper = unmap;

        _large.reset();
        _slabs.reset();
    }

    bool init() {
        arch::interrupt_spinlock_guard guard(_lock);

        // Idempotent after a successful init: a port may map the whole window
        // eagerly and the generic heap step then runs afterwards.  configure()
        // clears _ready first, so a reconfigured heap is mapped again.
        if (_ready.load(astia::memory_order::acquire))
            return true;

        if (_base == nullptr || _mapper == nullptr ||
            _bytes < sizeof(detail::block) + detail::alignment)
            return false;

        if (_initializing.load(astia::memory_order::acquire))
            return false;

        // Reserve the configuration while mapping invokes the frame allocator
        // and arch callback.  No partially built allocator is published, and
        // configure() cannot replace this snapshot until mapping finishes.
        _initializing.store(true, astia::memory_order::release);

        u8* const base = _base;

        const usz bytes = _bytes;

        const map_fn   mapper   = _mapper;
        const unmap_fn unmapper = _unmapper;

        guard.unlock();

        const bool mapped = map_backing(base, bytes, mapper, unmapper);

        arch::interrupt_spinlock_guard publish(_lock);

        _initializing.store(false, astia::memory_order::relaxed);

        if (!mapped)
            return false;

        // Tiny heaps (several host tests) get the whole window back for large
        // blocks; the slab arena only pays off once there is room for it.
        usz arena_bytes = 0;

        if (bytes >= 512_kib) {
            arena_bytes = detail::slab_arena_target;

            if (arena_bytes > bytes / 2)
                arena_bytes = bytes / 2;

            arena_bytes &= ~(detail::slab_bytes - 1);
        }

        u8* slab_base = reinterpret_cast<u8*>(
            align_up(reinterpret_cast<usz>(base), detail::slab_bytes));

        u8* large_start = base;

        if (arena_bytes >= detail::slab_bytes &&
            reinterpret_cast<usz>(slab_base) + arena_bytes <=
                reinterpret_cast<usz>(base) + bytes) {
            _slabs.initialize(slab_base, arena_bytes);

            large_start = slab_base + arena_bytes;
        }
        else {
            _slabs.initialize(nullptr, 0);
        }

        _large.initialize(large_start, reinterpret_cast<usz>(base) + bytes -
                                           reinterpret_cast<usz>(large_start));

        _ready.store(true, astia::memory_order::release);

        return true;
    }

    void unmap_kernel_page(u64 virt) {
        // Boot-time rollback only: no lock is held, and the frame allocator's
        // alloc/release are not concurrency-safe.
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
            kernel_frames().release(physical & ~static_cast<u64>(page_bytes - 1), 1);
    }

    void debug_audit(const char* where) {
#if defined(ASTIA_HEAP_DEBUG)
        // Serialise with alloc/free: the audit walks the same block list.
        // Callers must not already hold the heap lock.
        arch::interrupt_spinlock_guard guard(_lock);

        _large.audit(where);
#else
        (void) where;
#endif
    }

    bool ready() {
        arch::interrupt_spinlock_guard guard(_lock);

        return _ready.load(astia::memory_order::acquire) &&
               !_initializing.load(astia::memory_order::acquire);
    }

    optional<u8*> alloc(usz bytes) {
        if (bytes == 0)
            return error_t::einval;

        if (bytes > detail::max_value - (detail::alignment - 1))
            return error_t::enomem;

        if (!_ready.load(astia::memory_order::acquire) ||
            _initializing.load(astia::memory_order::acquire))
            return error_t::enomem;

        if (bytes <= detail::max_small_bytes) {
            u8* value = nullptr;

            if (_slabs.alloc(bytes, value))
                return value;
        }

        return _large.alloc(bytes);
    }

    optional<u8*> alloc_zeroed(usz bytes) {
        auto result = alloc(bytes);
        if (result)
            fill_zero(result.value, bytes);

        return result;
    }

    void free(void* ptr) {
        if (ptr == nullptr)
            return;

        if (!_ready.load(astia::memory_order::acquire) ||
            _initializing.load(astia::memory_order::acquire))
            return;

        if (_slabs.contains(ptr)) {
            _slabs.free(ptr);

            return;
        }

        _large.free(ptr);
    }

    usz used() {
        return _large.used() + _slabs.used();
    }

    usz capacity() {
        arch::interrupt_spinlock_guard guard(_lock);

        return _bytes >= sizeof(detail::block) + detail::alignment
                   ? _bytes - sizeof(detail::block)
                   : 0;
    }

    static core::task<void> step_heap(init::context&) {
        co_return (init()) ? astia::error_t::enone : astia::error_t::eio;
    }
} // namespace astia::mm::heap

ASTIA_INIT_STEP(memory, heap, astia::mm::heap::step_heap, "paging")
