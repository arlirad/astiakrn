#include "large.hpp"

#include <astia/memory.hpp>

namespace astia::mm::heap::detail {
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
        _head->free_next = nullptr;
        _head->free_prev = nullptr;
        _head->magic     = block_magic;
        _head->free      = true;
        _free            = _head;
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

        next->size      = b->size - need - sizeof(block);
        next->free      = true;
        next->free_next = nullptr;
        next->free_prev = nullptr;
        next->magic     = block_magic;
        next->prev      = b;
        next->next      = b->next;

        if (next->next != nullptr)
            next->next->prev = next;

        b->next = next;
        b->size = need;
    }

    inline void large_allocator::free_insert(block* b) {
        b->free_next = _free;
        b->free_prev = nullptr;

        if (_free != nullptr)
            _free->free_prev = b;

        _free = b;
    }

    inline void large_allocator::free_remove(block* b) {
        if (b->free_prev != nullptr)
            b->free_prev->free_next = b->free_next;
        else
            _free = b->free_next;

        if (b->free_next != nullptr)
            b->free_next->free_prev = b->free_prev;

        b->free_next = nullptr;
        b->free_prev = nullptr;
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
        for (block* b = _free; b != nullptr; b = b->free_next) {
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

            b->free      = false;
            b->free_next = nullptr;
            b->free_prev = nullptr;
            _used += b->size;

            return reinterpret_cast<u8*>(b) + sizeof(block);
        }

        return error_t::enomem;
    }

    void large_allocator::free(void* ptr) {
        if (ptr == nullptr)
            return;

        arch::interrupt_spinlock_guard guard(_lock);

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
