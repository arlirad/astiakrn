#include "large.hpp"

#include <astia/mm/heap.hpp>

#include <astia/memory.hpp>

namespace astia::mm::heap::detail {
    namespace {
        large_alloc_record records[large_alloc_log_capacity];
        volatile u32        record_count = 0;
    } // namespace

    [[noreturn]] __attribute__((weak)) void
    report_fatal(const char* where, const char* reason, u64 block, u64 base, usz bytes) {
        (void) where;
        (void) reason;
        (void) block;
        (void) base;
        (void) bytes;

        __builtin_trap();
    }

    void large_allocator::reset() {
        arch::interrupt_spinlock_guard guard(_lock);

        _head  = nullptr;
        _free  = nullptr;
        _base  = nullptr;
        _bytes = 0;
        _used  = 0;
    }

    void large_allocator::initialize(u8* base, usz bytes) {
        arch::interrupt_spinlock_guard guard(_lock);

        _base  = base;
        _bytes = bytes;
        _used  = 0;
        _head  = nullptr;
        _free  = nullptr;

        if (base == nullptr || bytes < sizeof(block) + alignment)
            return;

        _head            = reinterpret_cast<block*>(base);
        _head->size      = bytes - sizeof(block);
        _head->prev      = nullptr;
        _head->next      = nullptr;
        free_next(_head) = nullptr;
        free_prev(_head) = nullptr;
        _head->magic     = block_magic;
        _head->free      = true;
        _free            = _head;

#if defined(ASTIA_HEAP_DEBUG)
        // Self-read through the real TLB mapping (a debugger read of this
        // not-yet-faulted VA is unreliable).  If this differs from what was
        // just stored, the store and the load used different translations.
        if (_head->size != bytes - sizeof(block) || _head->magic != block_magic ||
            !_head->free || _free != _head)
            report_fatal("initialize", "header self-read mismatch",
                         reinterpret_cast<u64>(_head), reinterpret_cast<u64>(base),
                         _head->size);
#endif
    }

    void large_allocator::audit(const char* where) const {
        if (_head == nullptr)
            return;

        const u64 base  = reinterpret_cast<u64>(_base);
        const u64 limit = base + _bytes;

        const block* previous = nullptr;
        const block* current  = _head;

        const u64 maximum_blocks = _bytes / (sizeof(block) + alignment) + 1;
        u64       count          = 0;

        while (current != nullptr) {
            const u64 address = reinterpret_cast<u64>(current);

            if (address < base || address > limit - sizeof(block))
                report_fatal(where, "block outside the heap window", address, base,
                             _bytes);

            if (current->magic != block_magic)
                report_fatal(where, "bad block magic", address, base, current->size);

            if (current->prev != previous)
                report_fatal(where, "bad prev link", address, base, current->size);

            if (current->size == 0 || current->size > limit - address - sizeof(block))
                report_fatal(where, "bad block size", address, base, current->size);

            previous = current;
            current  = current->next;

            if (++count > maximum_blocks)
                report_fatal(where, "block list cycle", address, base, _bytes);
        }
    }

    /// Carve `need` bytes off `b` when the leftover could stand on its own
    /// (header + at least 16 payload bytes). `b` must already have been
    /// validated by the caller; subtraction keeps the arithmetic overflow-free.
    inline void large_allocator::split(block* b, usz need) {
        if (need > b->size)
            return;

        if ((b->size - need) < sizeof(block) + alignment)
            return;

        auto* next =
            reinterpret_cast<block*>(reinterpret_cast<u8*>(b) + sizeof(block) + need);

        next->size  = b->size - need - sizeof(block);
        next->free  = true;
        next->magic = block_magic;
        next->prev  = b;
        next->next  = b->next;

        if (next->next != nullptr)
            next->next->prev = next;

        b->next = next;
        b->size = need;
    }

    inline void large_allocator::free_insert(block* b) {
        free_next(b) = _free;
        free_prev(b) = nullptr;

        if (_free != nullptr)
            free_prev(_free) = b;

        _free = b;
    }

    inline void large_allocator::free_remove(block* b) {
        if (free_prev(b) != nullptr)
            free_next(free_prev(b)) = free_next(b);
        else
            _free = free_next(b);

        if (free_next(b) != nullptr)
            free_prev(free_next(b)) = free_prev(b);

        free_next(b) = nullptr;
        free_prev(b) = nullptr;
    }

    [[noreturn]] inline void
    large_allocator::corrupt(arch::interrupt_spinlock_guard& guard, const char* where,
                             const block* b, const char* reason) {
        guard.unlock();
        report_fatal(where, reason, static_cast<u64>(reinterpret_cast<usz>(b)),
                     static_cast<u64>(reinterpret_cast<usz>(_base)),
                     static_cast<u64>(_bytes));
    }

    inline void large_allocator::validate_block(arch::interrupt_spinlock_guard& guard,
                                                const window& w, const char* where,
                                                const block* b, bool adjacency) {
        const auto status = validate(w, b, adjacency);

        if (status != block_status::ok)
            corrupt(guard, where, b, status_name(status));
    }

    inline void large_allocator::coalesce(arch::interrupt_spinlock_guard& guard,
                                          const window& w, block* b) {
        validate_block(guard, w, "coalesce", b, true);

        if (b->next != nullptr)
            validate_block(guard, w, "coalesce", b->next, true);

        if (b->prev != nullptr)
            validate_block(guard, w, "coalesce", b->prev, true);

        if (b->next != nullptr && b->next->free) {
            free_remove(b->next);

            b->size += sizeof(block) + b->next->size;
            b->next = b->next->next;

            if (b->next != nullptr)
                b->next->prev = b;

            validate_block(guard, w, "coalesce", b, true);
        }

        if (b->prev != nullptr && b->prev->free) {
            free_remove(b->prev);

            b->prev->size += sizeof(block) + b->size;
            b->prev->next = b->next;

            if (b->next != nullptr)
                b->next->prev = b->prev;

            validate_block(guard, w, "coalesce", b->prev, true);
        }
    }

    optional<u8*> large_allocator::alloc(usz bytes) {
        if (bytes == 0)
            return error_t::einval;

        if (bytes > max_value - (alignment - 1))
            return error_t::enomem;

        const usz need = align_up(bytes, alignment);

        arch::interrupt_spinlock_guard guard(_lock);

        audit("alloc");

        if (!_head)
            return error_t::enomem;

        usz walked = 0;

        const window w{_base, _bytes};

        if (!w.valid())
            corrupt(guard, "alloc", _head, status_name(block_status::bad_window));

        const usz budget = w.max_blocks();

        if (_free == nullptr) {
            // Nothing can satisfy the request.  Walk the physical list once
            // with the budget so a corrupt cycle still traps instead of
            // silently turning into ENOMEM.
            for (block* b = _head; b != nullptr; b = b->next) {
                if (walked++ >= budget)
                    corrupt(guard, "alloc", b, status_name(block_status::list_cycle));
            }

            return error_t::enomem;
        }

        // Only free blocks are candidates, so a live, unfragmented heap is
        // O(1): splitting the head leaves the remainder at the head again.
        for (block* b = _free; b != nullptr; b = free_next(b)) {
            if (walked++ >= budget)
                corrupt(guard, "alloc", b, status_name(block_status::list_cycle));

            validate_block(guard, w, "alloc", b, false);

            if (b->size < need)
                continue;

            free_remove(b);

            validate_block(guard, w, "alloc", b, true);

            split(b, need);

            validate_block(guard, w, "alloc", b, true);

            if (b->next != nullptr && b->next->free)
                free_insert(b->next);

            b->free = false;
            _used += b->size;

            u8* const address = reinterpret_cast<u8*>(b) + sizeof(block);

#if defined(ASTIA_HEAP_DEBUG)
            // The grant must stay inside the heap window: a crossing block is
            // handed to the caller and faults later, far from the allocator.
            if (reinterpret_cast<usz>(address) + need > w.end())
                corrupt(guard, "alloc", b, "granted block crosses the window");
#endif

            if (bytes >= 0x10000) {
                const u32 index = record_count;

                records[index % large_alloc_log_capacity] = large_alloc_record{
                    static_cast<u64>(reinterpret_cast<usz>(address)),
                    static_cast<u64>(bytes),
                    static_cast<u64>(b->size),
                    static_cast<u64>(w.begin()),
                    static_cast<u64>(w.end()),
                    static_cast<u64>(reinterpret_cast<usz>(b)),
                    static_cast<u64>(reinterpret_cast<usz>(b->next)),
                    static_cast<u64>(reinterpret_cast<usz>(b->prev))};
                record_count = index + 1;
            }

            return address;
        }

        return error_t::enomem;
    }

    void large_allocator::free(void* ptr) {
        if (ptr == nullptr)
            return;

        arch::interrupt_spinlock_guard guard(_lock);

        audit("free");

        if (!_head)
            return;

        const window w{_base, _bytes};

        if (!w.valid())
            corrupt(guard, "free", _head, status_name(block_status::bad_window));

        // The header sits immediately before the payload, so free is O(1).
        // Stay inside the window before touching it: a foreign pointer must
        // not turn the subtraction into an invalid read.
        const usz address = reinterpret_cast<usz>(ptr);
        const usz begin   = w.begin();
        const usz end     = w.end();

        if (address < begin + sizeof(block) || address >= end ||
            (address % alignment) != 0)
            return;

        auto* b = reinterpret_cast<block*>(address - sizeof(block));

        if (b->magic != block_magic || b->free)
            return;

        validate_block(guard, w, "free", b, false);

        _used -= b->size;
        b->free = true;

        block* survivor = b->prev != nullptr && b->prev->free ? b->prev : b;

        coalesce(guard, w, b);
        free_insert(survivor);
    }

    usz large_allocator::used() const {
        arch::interrupt_spinlock_guard guard(_lock);

        return _used;
    }

    usz large_allocator::capacity() const {
        arch::interrupt_spinlock_guard guard(_lock);

        return _bytes >= sizeof(block) + alignment ? _bytes - sizeof(block) : 0;
    }
} // namespace astia::mm::heap::detail

namespace astia::mm::heap {
    const large_alloc_record* large_alloc_log(u32& count) {
        count = detail::record_count;

        return detail::records;
    }
} // namespace astia::mm::heap
