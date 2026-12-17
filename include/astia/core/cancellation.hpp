#pragma once

#include <astia/arch/spinlock_guard.hpp>
#include <astia/atomic.hpp>
#include <astia/common.hpp>
#include <astia/core/completion.hpp>
#include <astia/core/spinlock.hpp>

namespace astia::core {
    enum class cancel_reason : u8 {
        none,
        request,
        owner,
        detach,
        timeout,
        shutdown,
        user                = request,
        owner_release       = owner,
        device_detach       = detach,
        controller_shutdown = shutdown,
    };

    using cancellation_reason = cancel_reason;

    class clsource;

    /// One waiter's wake slot registered on a cancellation source.  The
    /// registrant owns the node (it lives in the waiting coroutine's frame)
    /// and must detach it before destroying it.  A source may hold any number
    /// of registrations, so every waiter observes the cancellation instead of
    /// competing for one shared slot.
    struct wake_registration {
        completion<u8>*    signal = nullptr;
        wake_registration* next   = nullptr;
    };

    /// A read-only cancellation stamp.  It observes its own source and every
    /// ancestor, so cancelling a process-wide source cancels all operation
    /// tokens created beneath it.  The nearest cancelled source supplies the
    /// reason.
    class cltoken {
        const clsource* _source     = nullptr;
        u64             _generation = 0;

        cltoken(const clsource* source, u64 generation)
            : _source(source), _generation(generation) {}

        friend class clsource;

        public:
        /// Attaches to a source that is never cancelled or reset.
        cltoken();

        const clsource* source() const {
            return _source;
        }

        u64 generation() const {
            return _generation;
        }

        /// True when the source epoch has been reset.
        bool stale() const;

        bool valid() const {
            return !stale();
        }

        /// True when the token can no longer authorize work: its source was
        /// cancelled or reset to a new epoch.
        bool          canceled() const;
        cancel_reason reason() const;
    };

    /// One cancellation source.  A source created from another becomes its
    /// child; cancellation is observed lazily by walking to the root, so a
    /// child created after the parent was cancelled sees it immediately and
    /// no child list has to be maintained.
    ///
    /// A parent must outlive its children.  Resetting a source bumps its
    /// generation, which makes tokens of every descendant stale.
    class clsource {
        atomic<u32> _state{0};
        // Kept 64-bit: cltoken mirrors this generation in its own u64 fields,
        // and the wide counter keeps a stale token unambiguous even after
        // 2^32 resets of the source.
        alignas(8) atomic<u64> _generation{1};
        const clsource*            _parent            = nullptr;
        u64                        _parent_generation = 0;
        mutable spinlock           _wake_lock;
        mutable wake_registration* _wake = nullptr;

        friend class cltoken;

        public:
        clsource() = default;

        struct child_tag {};

        explicit clsource(clsource& parent)
            : _parent(&parent), _parent_generation(parent.generation()) {}

        clsource(const clsource& parent, child_tag)
            : _parent(&parent), _parent_generation(parent.generation()) {}

        clsource(const clsource&)            = delete;
        clsource& operator=(const clsource&) = delete;

        cltoken token() const {
            return cltoken(this, generation());
        }

        u64 generation() const {
            return _generation.load(memory_order::acquire);
        }

        const clsource* parent() const {
            return _parent;
        }

        /// Register a wake slot.  The node must stay alive and attached
        /// until detach_wake, which every owner does before its frame ends.
        void attach_wake(wake_registration& value) const {
            arch::interrupt_spinlock_guard guard(_wake_lock);

            value.next = _wake;
            _wake      = &value;
        }

        void detach_wake(wake_registration& value) const {
            arch::interrupt_spinlock_guard guard(_wake_lock);

            wake_registration** link = &_wake;

            while (*link != nullptr) {
                if (*link == &value) {
                    *link      = value.next;
                    value.next = nullptr;

                    return;
                }

                link = &(*link)->next;
            }
        }

        /// The most recently registered wake signal, or null.  Legacy
        /// single-slot users (tcp/udp waits, accept) observe the newest one.
        completion<u8>* wake_signal() const {
            arch::interrupt_spinlock_guard guard(_wake_lock);

            return _wake != nullptr ? _wake->signal : nullptr;
        }

        bool cancel(cancel_reason reason = cancel_reason::request) {
            u32       expected = 0;
            const u32 value    = 1u | (static_cast<u32>(reason) << 1);

            if (!_state.compare_exchange_strong(expected, value))
                return false;

            // Hand every registered wake its signal.  The registrations stay
            // owned by the waiters, so cancel only unlinks them; each waiter
            // detaches (a no-op now) before its frame ends.
            while (true) {
                completion<u8>* signal = nullptr;

                {
                    arch::interrupt_spinlock_guard guard(_wake_lock);

                    wake_registration* entry = _wake;
                    if (entry == nullptr)
                        break;

                    _wake       = entry->next;
                    entry->next = nullptr;
                    signal      = entry->signal;
                }

                if (signal != nullptr)
                    signal->complete_deferred(1);
            }

            return true;
        }

        bool request(cancel_reason reason = cancel_reason::request) {
            return cancel(reason);
        }

        void reset() {
            _state.store(0, memory_order::release);

            u64 generation = _generation.load(memory_order::relaxed);

            generation = generation == ~u64{0} ? 1 : generation + 1;

            _generation.store(generation, memory_order::release);
        }

        private:
        bool _current(u64 generation) const {
            return generation != 0 && this->generation() == generation;
        }

        /// True when no ancestor has been reset since this source was created.
        bool _chain_current() const {
            const clsource* child = this;

            while (child->_parent != nullptr) {
                if (child->_parent->generation() != child->_parent_generation)
                    return false;

                child = child->_parent;
            }

            return true;
        }

        bool _requested() const {
            return (_state.load(memory_order::acquire) & 1u) != 0;
        }

        cancel_reason _reason() const {
            return static_cast<cancel_reason>(_state.load(memory_order::acquire) >> 1);
        }
    };

    /// Source for default-constructed tokens.  It is never cancelled or
    /// reset, so a default token is valid and authorizes work.
    inline constinit clsource unrestricted_source;

    inline cltoken::cltoken()
        : _source(&unrestricted_source), _generation(unrestricted_source.generation()) {}

    inline bool cltoken::stale() const {
        return _source == nullptr || !_source->_current(_generation) ||
               !_source->_chain_current();
    }

    inline bool cltoken::canceled() const {
        if (stale())
            return true;

        for (const clsource* source = _source; source != nullptr;
             source                 = source->_parent) {
            if (source->_requested())
                return true;
        }

        return false;
    }

    inline cancel_reason cltoken::reason() const {
        if (stale())
            return cancel_reason::none;

        for (const clsource* source = _source; source != nullptr;
             source                 = source->_parent) {
            if (source->_requested())
                return source->_reason();
        }

        return cancel_reason::none;
    }
} // namespace astia::core
