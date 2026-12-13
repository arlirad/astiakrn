#pragma once

#include <astia/arch/spinlock_guard.hpp>
#include <astia/common.hpp>
#include <astia/core/cancellation.hpp>
#include <astia/core/completion.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>
#include <astia/core/timeout.hpp>

namespace astia::core {
    /// A cancellable, timed condition variable for coroutines.
    ///
    /// Waiters are linked FIFO from their own coroutine frames - no
    /// allocation in the steady state.  The owner keeps the condition and
    /// re-checks it after every wait; `generation()` closes the window
    /// between that check and the wait itself:
    ///
    ///     const u64 generation = queue.generation();
    ///     if (ready())
    ///         ...
    ///     co_await queue.wait(events, generation, token, timeout_ns);
    ///
    /// A wake between the sample and the wait makes `wait()` return without
    /// suspending.  `wake()` may run from IRQ or peer context: it unlinks the
    /// matching waiters under the queue lock and completes them outside it
    /// through the resume queue.
    class wait_queue {
        public:
        wait_queue()                             = default;
        wait_queue(const wait_queue&)            = delete;
        wait_queue& operator=(const wait_queue&) = delete;

        u64 generation() const {
            arch::interrupt_spinlock_guard guard(_lock);

            return _generation;
        }

        u32 waiters() const {
            arch::interrupt_spinlock_guard guard(_lock);

            return _waiters;
        }

        /// Suspend until wake() reports an event in `events`, the token is
        /// canceled, or the timeout expires.  `generation` is the value
        /// sampled before the caller checked its condition.  Returns the
        /// reported mask (0 when nothing was reported or on timeout) or
        /// fails with ecanceled.  The caller always re-checks.
        task<u32> wait(u32 events, u64 generation, cltoken token = {},
                       u64 timeout_ns = 0) {
            timeout_source timeout(token, timeout_ns);

            const cltoken effective = timeout.token();

            waiter node{};

            node.events = events;

            // One wake slot per observed source: the caller's token and,
            // when a timer is armed, the timeout's child source.  Each slot
            // points at this waiter's own completion, so concurrent waiters
            // never compete for a shared signal.
            wake_registration token_wake{&node.done};
            wake_registration timeout_wake{&node.done};

            if (token.source() != nullptr)
                token.source()->attach_wake(token_wake);

            if (effective.source() != nullptr && effective.source() != token.source())
                effective.source()->attach_wake(timeout_wake);

            struct registration_scope {
                cltoken            token;
                cltoken            effective;
                wake_registration& token_wake;
                wake_registration& timeout_wake;

                ~registration_scope() {
                    if (token.source() != nullptr)
                        token.source()->detach_wake(token_wake);

                    if (effective.source() != nullptr &&
                        effective.source() != token.source())
                        effective.source()->detach_wake(timeout_wake);
                }
            } registrations{token, effective, token_wake, timeout_wake};

            if (effective.canceled()) {
                if (timeout.expired())
                    co_return u32{0};

                co_return error_t::ecanceled;
            }

            if (!arm(node, generation))
                co_return u32{0};

            {
                wait_scope scope(*this, node);

                auto result = co_await node.done;

                if (!result) {
                    if (timeout.expired())
                        co_return u32{0};

                    co_return error_t::ecanceled;
                }
            }

            if (effective.canceled()) {
                if (timeout.expired())
                    co_return u32{0};

                co_return error_t::ecanceled;
            }

            co_return node.reported;
        }

        /// Report `events` to every matching waiter (0 matches all) and bump
        /// the generation so a caller that sampled it before checking its
        /// condition does not block on a wake it missed.  Safe from IRQ and
        /// peer context.
        void wake(u32 events = 0) {
            while (true) {
                completion<u8>* ready = nullptr;

                {
                    arch::interrupt_spinlock_guard guard(_lock);

                    ++_generation;

                    waiter* previous = nullptr;
                    waiter* entry    = _head;

                    while (entry != nullptr) {
                        if (events == 0 || (entry->events & events) != 0) {
                            if (previous != nullptr)
                                previous->next = entry->next;
                            else
                                _head = entry->next;

                            if (_tail == entry)
                                _tail = previous;

                            --_waiters;

                            entry->reported =
                                events == 0 ? entry->events : (events & entry->events);
                            entry->next = nullptr;
                            ready       = &entry->done;

                            break;
                        }

                        previous = entry;
                        entry    = entry->next;
                    }
                }

                if (ready == nullptr)
                    return;

                ready->complete_deferred(1);
            }
        }

        private:
        struct waiter {
            waiter*        next     = nullptr;
            u32            events   = 0;
            u32            reported = 0;
            completion<u8> done{};
        };

        class wait_scope {
            public:
            wait_scope(wait_queue& owner, waiter& value)
                : _owner(&owner), _value(&value) {}

            ~wait_scope() {
                if (_owner != nullptr && _value != nullptr)
                    _owner->unlink(*_value);
            }

            wait_scope(const wait_scope&)            = delete;
            wait_scope& operator=(const wait_scope&) = delete;

            private:
            wait_queue* _owner = nullptr;
            waiter*     _value = nullptr;
        };

        bool arm(waiter& value, u64 generation) {
            arch::interrupt_spinlock_guard guard(_lock);

            if (_generation != generation)
                return false;

            value.next = nullptr;

            if (_tail != nullptr)
                _tail->next = &value;
            else
                _head = &value;

            _tail = &value;

            ++_waiters;

            return true;
        }

        void unlink(waiter& value) {
            arch::interrupt_spinlock_guard guard(_lock);

            waiter* previous = nullptr;
            waiter* entry    = _head;

            while (entry != nullptr) {
                if (entry == &value) {
                    if (previous != nullptr)
                        previous->next = entry->next;
                    else
                        _head = entry->next;

                    if (_tail == entry)
                        _tail = previous;

                    --_waiters;

                    return;
                }

                previous = entry;
                entry    = entry->next;
            }
        }

        mutable spinlock _lock;
        waiter*          _head       = nullptr;
        waiter*          _tail       = nullptr;
        u32              _waiters    = 0;
        u64              _generation = 0;
    };
} // namespace astia::core
