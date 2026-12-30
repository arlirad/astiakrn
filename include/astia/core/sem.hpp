#pragma once

#include <astia/core/resume_queue.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>

#include <coroutine>

namespace astia::core {
    /// Move-only proof that a `sem` or `mutex` was acquired.  It carries no
    /// destructor action: `sem::release()` and `mutex::unlock(permit)` are
    /// explicit so a caller can hand the wake-up to another context.
    class permit {
        public:
        permit()                         = default;
        permit(const permit&)            = default;
        permit& operator=(const permit&) = default;

        bool valid() const {
            return _owner != nullptr;
        }

        private:
        friend class sem;
        friend class mutex;

        permit(void* owner, bool is_mutex) : _owner(owner), _mutex(is_mutex) {}

        void* _owner = nullptr;
        bool  _mutex = false;
    };

    namespace detail {
        struct sem_waiter {
            std::coroutine_handle<> handle{};
            sem_waiter*             next = nullptr;
        };

        /// Hand one waiter's continuation to the owning thread.  The CPU queue
        /// is the normal path; the inline fallback exists for early boot and
        /// for host tests, where the queue is not initialised.  Callers must
        /// therefore not hand off from IRQ context before the scheduler starts.
        inline void resume_waiter(sem_waiter& waiter) {
            if (!schedule_resume(waiter.handle))
                resume_coroutine_root(waiter.handle);
        }
    } // namespace detail

    /// Counting semaphore.  Async is the native form; a blocking caller can
    /// drive `acquire()` through the task/pump adapter.
    ///
    /// Accounting and the queue are protected by a short spinlock.  The waiter
    /// node lives in the awaiting coroutine frame, so the steady state does
    /// not allocate.
    class sem {
        public:
        explicit sem(u32 initial) : _count(initial) {}

        task<permit> acquire() {
            if (try_acquire())
                co_return permit(this, false);

            co_await wait_awaiter{*this};

            co_return permit(this, false);
        }

        bool try_acquire() {
            spinlock_guard guard(_lock);

            if (_count == 0)
                return false;

            --_count;

            return true;
        }

        /// Give one permit back.  Safe from IRQ/completion context: the waiter
        /// continuation is queued on the owning CPU, not resumed inline.
        void release() {
            detail::sem_waiter* waiter = nullptr;

            {
                spinlock_guard guard(_lock);

                waiter = _head;

                if (waiter != nullptr) {
                    _head = waiter->next;
                    if (_head == nullptr)
                        _tail = nullptr;

                    waiter->next = nullptr;

                    --_waiters;
                }
                else {
                    ++_count;
                }
            }

            if (waiter != nullptr)
                detail::resume_waiter(*waiter);
        }

        u32 count() const {
            spinlock_guard guard(_lock);

            return _count;
        }

        u32 waiters() const {
            spinlock_guard guard(_lock);

            return _waiters;
        }

        private:
        struct wait_awaiter {
            sem&               owner;
            detail::sem_waiter waiter{};

            bool await_ready() const noexcept {
                return false;
            }

            bool await_suspend(std::coroutine_handle<> handle) noexcept {
                return owner.enqueue(handle, waiter);
            }

            void await_resume() noexcept {}
        };

        bool enqueue(std::coroutine_handle<> handle, detail::sem_waiter& waiter) {
            spinlock_guard guard(_lock);

            if (_count != 0) {
                --_count;

                return false;
            }

            waiter.handle = handle;
            waiter.next   = nullptr;

            if (_tail != nullptr)
                _tail->next = &waiter;
            else
                _head = &waiter;

            _tail = &waiter;

            ++_waiters;

            return true;
        }

        mutable spinlock    _lock;
        u32                 _count   = 0;
        u32                 _waiters = 0;
        detail::sem_waiter* _head    = nullptr;
        detail::sem_waiter* _tail    = nullptr;
    };

    /// Non-recursive FIFO mutex.  `unlock(permit)` hands the lock directly to
    /// the next waiter; the lock therefore never becomes briefly available to
    /// a new caller and the wake order stays FIFO.
    class mutex {
        public:
        task<permit> lock() {
            auto fast = try_lock();

            if (fast.valid())
                co_return fast;

            co_await wait_awaiter{*this};

            co_return permit(this, true);
        }

        permit try_lock() {
            spinlock_guard guard(_lock);

            if (_locked)
                return permit{};

            _locked = true;

            return permit(this, true);
        }

        void unlock(permit token) {
            if (token._owner != this || !token._mutex)
                return;

            detail::sem_waiter* waiter = nullptr;

            {
                spinlock_guard guard(_lock);

                waiter = _head;

                if (waiter != nullptr) {
                    _head = waiter->next;
                    if (_head == nullptr)
                        _tail = nullptr;

                    waiter->next = nullptr;

                    --_waiters;
                }
                else {
                    _locked = false;
                }
            }

            if (waiter != nullptr)
                detail::resume_waiter(*waiter);
        }

        bool locked() const {
            spinlock_guard guard(_lock);

            return _locked;
        }

        u32 waiters() const {
            spinlock_guard guard(_lock);

            return _waiters;
        }

        private:
        struct wait_awaiter {
            mutex&             owner;
            detail::sem_waiter waiter{};

            bool await_ready() const noexcept {
                return false;
            }

            bool await_suspend(std::coroutine_handle<> handle) noexcept {
                return owner.enqueue(handle, waiter);
            }

            void await_resume() noexcept {}
        };

        bool enqueue(std::coroutine_handle<> handle, detail::sem_waiter& waiter) {
            spinlock_guard guard(_lock);

            if (!_locked) {
                _locked = true;

                return false;
            }

            waiter.handle = handle;
            waiter.next   = nullptr;

            if (_tail != nullptr)
                _tail->next = &waiter;
            else
                _head = &waiter;

            _tail = &waiter;

            ++_waiters;

            return true;
        }

        mutable spinlock    _lock;
        bool                _locked  = false;
        u32                 _waiters = 0;
        detail::sem_waiter* _head    = nullptr;
        detail::sem_waiter* _tail    = nullptr;
    };
} // namespace astia::core
