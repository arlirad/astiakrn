#pragma once

#include <astia/arch/spinlock_guard.hpp>
#include <astia/common.hpp>
#include <astia/core/spinlock.hpp>

// Exact ownership bookkeeping for heap-allocated SPARC contexts.
//
// The heap is not a context pool: an arbitrary address inside the heap window
// is neither a live context nor safe to dereference as one.  Every context
// allocated from the heap is therefore linked into this registry when
// context_create() succeeds and unlinked when context_destroy() releases it;
// ownership is a membership question, never an address-range question.
namespace astia::arch::sparc {
    /// One live heap context's place in the registry.  Embedded in
    /// `arch::context`.  The owner address is stored explicitly so a lookup
    /// compares candidate pointers against recorded owners without recovering
    /// a container from a member offset.
    struct context_registry_link {
        void*                  owner = nullptr;
        context_registry_link* next  = nullptr;
        context_registry_link* prev  = nullptr;
    };

    /// Intrusive doubly-linked list of live heap contexts.
    ///
    /// Every operation is serialized by an interrupt-safe private spinlock:
    /// masking interrupts on the local CPU alone only kept a single CPU's
    /// handlers out, while another CPU could still walk or mutate the list.
    /// The guard masks interrupts before taking the lock, so an IRQ on the
    /// holder's CPU cannot spin forever on it, and callers that already hold
    /// arch::interrupt_guard (context_create()/context_destroy()) simply nest:
    /// a nested interrupt_guard is a no-op.
    class context_registry {
        public:
        void push(void* owner, context_registry_link& link) {
            astia::arch::interrupt_spinlock_guard guard(_lock);

            link.owner = owner;
            link.prev  = nullptr;
            link.next  = _head;

            if (_head != nullptr)
                _head->prev = &link;

            _head = &link;

            ++_count;
        }

        /// Unlink a link that push() registered.  The caller must own it.
        void remove(context_registry_link& link) {
            astia::arch::interrupt_spinlock_guard guard(_lock);

            if (link.prev != nullptr)
                link.prev->next = link.next;
            else
                _head = link.next;

            if (link.next != nullptr)
                link.next->prev = link.prev;

            link = {};

            --_count;
        }

        /// Whether `owner` is exactly the base address of a live heap context.
        bool contains(const void* owner) const {
            astia::arch::interrupt_spinlock_guard guard(_lock);

            for (const context_registry_link* entry = _head; entry != nullptr;
                 entry                              = entry->next) {
                if (entry->owner == owner)
                    return true;
            }

            return false;
        }

        u32 count() const {
            astia::arch::interrupt_spinlock_guard guard(_lock);

            return _count;
        }

        bool empty() const {
            astia::arch::interrupt_spinlock_guard guard(_lock);

            return _head == nullptr;
        }

        private:
        /// Guards every read and write of the list below.  Mutable so the
        /// const observers can take it.
        mutable core::spinlock _lock{};
        context_registry_link* _head  = nullptr;
        u32                    _count = 0;
    };

    /// Whether `value` is a context this port owns: a used slot of the static
    /// pool, or a heap context present in `registry`.  The pointer is
    /// classified by address before any of its fields are read, so a stale or
    /// wild value is rejected instead of dereferenced.  A pointer inside the
    /// heap window that is not a registered context is not owned.
    template <typename Context>
    bool context_is_owned(Context* value, Context* pool, const bool* pool_used,
                          u32 pool_size, const context_registry& registry) {
        if (value == nullptr)
            return false;

        for (u32 index = 0; index < pool_size; ++index) {
            if (&pool[index] == value)
                return pool_used[index];
        }

        return registry.contains(value);
    }
} // namespace astia::arch::sparc
