#pragma once

#include <astia/arch/spinlock_guard.hpp>
#include <astia/common.hpp>
#include <astia/core/cancellation.hpp>
#include <astia/core/completion.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>

namespace astia::core {
    /// A cancellable condition variable for coroutines.
    ///
    /// Waiters are linked FIFO from their own coroutine frames - no
    /// allocation in the steady state.  The owner keeps the condition and
    /// re-checks it after every wait; `generation()` closes the window
    /// between that check and the wait itself:
    ///
    ///     const u64 generation = queue.generation();
    ///     if (ready())
    ///         ...
    ///     co_await queue.wait(events, generation, token);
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

        /// Suspend until wake() reports an event in `events` or the token is
        /// canceled.  `generation` is the value sampled before the caller
        /// checked its condition.  Returns the reported mask (0 when a wake
        /// was missed) or fails with ecanceled.  The caller always re-checks;
        /// a timeout composes by passing `timeout_source::token()` and
        /// checking `expired()` afterwards.
        task<u32> wait(u32 events, u64 generation, cltoken token = {}) {
            waiter node{};

            node.events = events;

            // The registration points at this waiter's own completion, so
            // concurrent waiters never compete for a shared signal.
            wake_registration registration{&node.done};

            if (token.source() != nullptr)
                token.source()->attach_wake(registration);

            struct registration_scope {
                cltoken            token;
                wake_registration& registration;

                ~registration_scope() {
                    if (token.source() != nullptr)
                        token.source()->detach_wake(registration);
                }
            } registrations{token, registration};

            if (token.canceled())
                co_return error_t::ecanceled;

            if (!arm(node, generation))
                co_return u32{0};

            {
                wait_scope scope(*this, node);

                auto result = co_await node.done;

                if (!result)
                    co_return error_t::ecanceled;
            }

            if (token.canceled())
                co_return error_t::ecanceled;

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
