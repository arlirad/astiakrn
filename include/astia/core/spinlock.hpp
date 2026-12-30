#pragma once

#include <astia/arch/cpu.hpp>
#include <astia/arch/timer.hpp>
#include <astia/atomic.hpp>
#include <astia/common.hpp>

#if defined(__SANITIZE_THREAD__)
extern "C" void __tsan_acquire(void const*);
extern "C" void __tsan_release(void const*);
#define ASTIA_TSAN_ACQUIRE(value) __tsan_acquire(value)
#define ASTIA_TSAN_RELEASE(value) __tsan_release(value)
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
extern "C" void __tsan_acquire(void const*);
extern "C" void __tsan_release(void const*);
#define ASTIA_TSAN_ACQUIRE(value) __tsan_acquire(value)
#define ASTIA_TSAN_RELEASE(value) __tsan_release(value)
#else
#define ASTIA_TSAN_ACQUIRE(value) ((void) 0)
#define ASTIA_TSAN_RELEASE(value) ((void) 0)
#endif
#else
#define ASTIA_TSAN_ACQUIRE(value) ((void) 0)
#define ASTIA_TSAN_RELEASE(value) ((void) 0)
#endif

namespace astia::core {
#if defined(ASTIA_LOCK_DIAGNOSTICS)
    /// Holds at least this long are reported: a spinlock is held with
    /// interrupts off, so anything above a couple of milliseconds is a
    /// suspect.
    inline constexpr u64 spinlock_slow_hold_ns = 2'000'000;

    /// Print one slow-hold report.  Called after the lock is released, from
    /// whatever context held it; it must not take a lock itself.
    void report_slow_spinlock(const void* lock, u32 cpu, u64 held_ns);
#endif

    /// Minimal test-and-set spinlock.
    ///
    /// Frames are handed out from every CPU once SMP comes up, so the
    /// allocator is serialised with one of these. It does *not* touch
    /// interrupts: callers that may race with an interrupt handler taking
    /// the same lock must mask interrupts around it — arch::interrupt_guard
    /// does that scoped (mask before locking, restore after unlocking).
    class spinlock {
        public:
        spinlock()                           = default;
        spinlock(const spinlock&)            = delete;
        spinlock& operator=(const spinlock&) = delete;

        /// One attempt at taking the lock; false if another CPU holds it.
        /// Panic paths use this to bound how long they wait.
        bool try_lock() {
            if (astia::atomic_ref<bool>(_flag).exchange(true,
                                                        astia::memory_order::acquire))
                return false;

            ASTIA_TSAN_ACQUIRE(&_flag);

            return true;
        }

        void lock() {
            while (!try_lock()) {
                arch::cpu::relax();
            }

#if defined(ASTIA_LOCK_DIAGNOSTICS)
            _holder_cpu = arch::cpu::current_index();
            _acquired   = arch::timer_ns();
#endif
        }

        void unlock() {
#if defined(ASTIA_LOCK_DIAGNOSTICS)
            const u64 held_ns = _acquired != 0 ? arch::timer_ns() - _acquired : 0;
            const u32 cpu     = _holder_cpu;

            _acquired = 0;
#endif
            ASTIA_TSAN_RELEASE(&_flag);
            astia::atomic_ref<bool>(_flag).store(false, astia::memory_order::release);
#if defined(ASTIA_LOCK_DIAGNOSTICS)
            if (held_ns >= spinlock_slow_hold_ns)
                report_slow_spinlock(this, cpu, held_ns);
#endif
        }

        private:
        bool _flag = false;
#if defined(ASTIA_LOCK_DIAGNOSTICS)
        u64 _acquired   = 0;
        u32 _holder_cpu = 0;
#endif
    };

    /// Scoped (RAII) lock guard.
    class spinlock_guard {
        public:
        explicit spinlock_guard(spinlock& lock) : _gate(), _lock(&lock) {
            _lock->lock();
        }

        ~spinlock_guard() {
            unlock();
        }

        spinlock_guard(const spinlock_guard&)            = delete;
        spinlock_guard& operator=(const spinlock_guard&) = delete;

        void unlock() {
            if (_lock != nullptr) {
                _lock->unlock();

                _lock = nullptr;

                _gate.unlock();
            }
        }

        private:
        // Mask interrupts before taking the lock: the scheduler can run
        // deferred continuations from the timer safe point, and an IRQ that
        // interrupted a holder on this CPU must not re-enter the same lock.
        arch::interrupt_guard _gate;
        spinlock*             _lock;
    };
} // namespace astia::core

#undef ASTIA_TSAN_ACQUIRE
#undef ASTIA_TSAN_RELEASE
