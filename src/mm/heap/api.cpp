#include <astia/arch/cpu.hpp>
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

        // Serialises growth of the window.  Never held together with _lock:
        // grow() runs from alloc(), which does not hold it.
        core::spinlock _grow_lock{};

        u8*        _base     = nullptr;
        usz        _bytes    = 0;
        map_fn     _mapper   = nullptr;
        unmap_fn   _unmapper = nullptr;
        prepare_fn _prepare  = nullptr;

        /// End of the prepared + mapped window.  Grows in 2 MiB chunks up to
        /// `_base + _bytes`; published with release so an IRQ installer sees
        /// tables before it sees the range.
        astia::atomic<u64> _window_end{0};

        constexpr u64 grow_chunk = 2 * 1024 * 1024;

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

        /// Extend the window by whole 2 MiB chunks: prepare the tables, take
        /// the frames (leaf installs only), then hand the range to the large
        /// allocator.  Only callable from thread context: interrupt context
        /// must fail with ENOMEM instead of building tables.
        bool grow(usz need) {
            if (_prepare == nullptr || arch::cpu::in_interrupt())
                return false;

            arch::interrupt_spinlock_guard guard(_grow_lock);

            const u64 end = _window_end.load(astia::memory_order::acquire);
            const u64 cap = reinterpret_cast<u64>(_base) + _bytes;

            if (end >= cap)
                return false;

            const u64 wanted =
                align_up(need + sizeof(detail::block) + detail::alignment, grow_chunk);

            u64 chunk = grow_chunk;

            while (chunk < wanted && chunk <= (cap - end) / 2) {
                chunk *= 2;
            }

            if (chunk > cap - end)
                chunk = cap - end;

            chunk &= ~(grow_chunk - 1);
            if (chunk == 0)
                return false;

            if (!_prepare(reinterpret_cast<u64>(_base),
                          (end + chunk - reinterpret_cast<u64>(_base)) / page_bytes))
                return false;

            for (u64 off = 0; off < chunk; off += page_bytes) {
                const u64 frame = kernel_frames().alloc(1, frame_flags::zeroed);

                if (frame == allocator::invalid_frame || !_mapper(end + off, frame))
                    return false;
            }

            if (!_large.grow(reinterpret_cast<u8*>(end), chunk))
                return false;

            _window_end.store(end + chunk, astia::memory_order::release);

            return true;
        }
    } // namespace

    void configure(void* base, usz bytes, map_fn map, unmap_fn unmap,
                   prepare_fn prepare) {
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
        _prepare  = prepare;

        _window_end.store(0, astia::memory_order::relaxed);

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

        const map_fn     mapper   = _mapper;
        const unmap_fn   unmapper = _unmapper;
        const prepare_fn prepare  = _prepare;

        guard.unlock();

        // The VA split is pure arithmetic; compute it before mapping so the
        // lazy path knows which leaves it still has to back.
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

        bool have_arena = false;

        if (arena_bytes >= detail::slab_bytes &&
            reinterpret_cast<usz>(slab_base) + arena_bytes <=
                reinterpret_cast<usz>(base) + bytes) {
            have_arena  = true;
            large_start = slab_base + arena_bytes;
        }

        // Start with one 2 MiB large chunk; the rest of the window grows on
        // demand through grow().
        u64 window_end = reinterpret_cast<u64>(base) + bytes;

        bool mapped = true;

        if (prepare != nullptr) {
            window_end = reinterpret_cast<u64>(large_start) + grow_chunk;

            if (window_end > reinterpret_cast<u64>(base) + bytes)
                window_end = reinterpret_cast<u64>(base) + bytes;

            mapped = prepare(reinterpret_cast<u64>(base),
                             (window_end - reinterpret_cast<u64>(base)) / page_bytes);
            if (mapped)
                mapped = map_backing(large_start,
                                     window_end - reinterpret_cast<u64>(large_start),
                                     mapper, unmapper);
        }
        else {
            mapped = map_backing(base, bytes, mapper, unmapper);
        }

        arch::interrupt_spinlock_guard publish(_lock);

        _initializing.store(false, astia::memory_order::relaxed);

        if (!mapped)
            return false;

        if (have_arena)
            _slabs.initialize(slab_base, arena_bytes,
                              prepare != nullptr ? mapper : nullptr);
        else
            _slabs.initialize(nullptr, 0);

        _large.initialize(large_start, window_end - reinterpret_cast<u64>(large_start));
        _window_end.store(window_end, astia::memory_order::release);

        _ready.store(true, astia::memory_order::release);

        return true;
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

    bool contains(const void* ptr) {
        arch::interrupt_spinlock_guard guard(_lock);

        if (ptr == nullptr || _base == nullptr ||
            !_ready.load(astia::memory_order::acquire))
            return false;

        const usz address = reinterpret_cast<usz>(ptr);
        const usz begin   = reinterpret_cast<usz>(_base);

        return address >= begin && address - begin < _bytes;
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

        optional<u8*> result = _large.alloc(bytes);

        if (!result && grow(bytes))
            result = _large.alloc(bytes);

        return result;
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
