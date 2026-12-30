#include "thread.hpp"

#if defined(__mips__)
extern "C" volatile astia::u32 astia_mips_thread_prepare_snapshot[5]{};
#endif

#include <astia/api/errno.h>
#include <astia/arch/cpu.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/atomic.hpp>
#include <astia/core/task.hpp>
#include <astia/mm/heap.hpp>

#include "../core/panic.hpp"
#include "proc.hpp"
#include "scheduler.hpp"

namespace astia::arch {
    /// Optional: saved trap depth of a suspended context (0 when the port
    /// does not track one).  Weak so ports without per-thread trap state
    /// link unchanged.
    u32 context_saved_trap_depth(const context* value) __attribute__((weak));
} // namespace astia::arch

namespace astia::proc {
    namespace {
        // The exec path (process::load_user_file_async -> lookup_vfs_socket ->
        // fs::path_service::resolve_from) nests deeply enough to use ~15.2 KiB
        // of kernel stack on a clean boot, and timer interrupts can nest on
        // top of it; a 16 KiB stack overran its heap block. 64 KiB leaves
        // headroom for the deepest path plus interrupt frames.
        constexpr usz kernel_stack_bytes         = 64_kib;
        constexpr usz kernel_stack_guard_bytes   = 0x100;
        constexpr u8  kernel_stack_fill          = 0xA5;
        constexpr u32 kernel_stack_sample_period = 16;
        constexpr usz kernel_stack_sample_bytes  = 256;

        extern "C" [[noreturn]] void thread_trampoline() {
            thread* current = proc::current_thread();

            // A thread starts outside an interrupt-return frame. Ensure
            // it inherits the normal kernel execution state even when
            // its first context was selected by a timer hook.
            arch::cpu::interrupts();
            current->state(thread_state::running);
            current->run_entry();
            current->exit();

            while (true) {
                arch::cpu::halt();
            }
        }
    }

    thread::thread(process* owner, tid_t id)
        : _owner(owner), _tid(id), _context(arch::context_create()) {
        // Ports with recyclable contexts return a token for this claim; it is
        // the only thing that distinguishes this owner from a stale pointer to
        // the same slot after it has been handed out again.
        if (arch::astia_context_claim_token != nullptr)
            _context_token = arch::astia_context_claim_token(_context);
    }

    thread::~thread() {
        // Destruction can happen on an interruptible join path, not only in
        // scheduler::reap_dead_threads(); both operations take allocator
        // state protected by locks.
        arch::interrupt_guard gate;

        // Context first: it carries the saved trap depth, and the stack may
        // only be released once no trap frame can still point into it.
        if (arch::astia_context_destroy_owned != nullptr)
            (void) arch::astia_context_destroy_owned(_context, _context_token);
        else
            arch::context_destroy(_context);

        _context       = nullptr;
        _context_token = 0;

        release_kernel_stack();
    }

    void thread::check_kernel_stack_guard() const {
        if (_kernel_stack == nullptr || _kernel_stack_size < kernel_stack_guard_bytes)
            return;

        const auto* bytes = static_cast<const volatile u8*>(_kernel_stack);

        for (usz offset = 0; offset < kernel_stack_guard_bytes; ++offset) {
            if (bytes[offset] != kernel_stack_fill)
                core::kpanic("proc: kernel stack guard overwritten tid=%u", _tid);
        }
    }

    void thread::sample_kernel_stack() {
        if (_kernel_stack == nullptr || _kernel_stack_size == 0)
            return;

        check_kernel_stack_guard();

        if (_kernel_stack_sample_count != 0) {
            --_kernel_stack_sample_count;

            return;
        }

        _kernel_stack_sample_count = kernel_stack_sample_period - 1;

        const auto* bytes = static_cast<const volatile u8*>(_kernel_stack);
        const auto* words = static_cast<const volatile u64*>(_kernel_stack);

        constexpr u64 fill_word = u64{0xA5A5A5A5A5A5A5A5};
        const usz     end       = _kernel_stack_scan_offset;
        const usz     begin =
            end > kernel_stack_sample_bytes ? end - kernel_stack_sample_bytes : 0;
        usz offset = begin;

        while (offset + sizeof(u64) <= end) {
            if (words[offset / sizeof(u64)] != fill_word) {
                for (usz byte = offset; byte < offset + sizeof(u64); ++byte) {
                    if (bytes[byte] != kernel_stack_fill) {
                        const usz used = _kernel_stack_size - byte;
                        if (used > _kernel_stack_high_water)
                            _kernel_stack_high_water = used;
                    }
                }
            }

            offset += sizeof(u64);
        }

        while (offset < end) {
            if (bytes[offset] != kernel_stack_fill) {
                const usz used = _kernel_stack_size - offset;
                if (used > _kernel_stack_high_water)
                    _kernel_stack_high_water = used;
            }

            ++offset;
        }

        _kernel_stack_scan_offset = begin == 0 ? _kernel_stack_size : begin;
    }

    bool thread::allocate_kernel_stack() {
        auto stack = mm::heap::alloc(kernel_stack_bytes);

        if (!stack || _context == nullptr) {
            if (stack)
                mm::heap::free(stack.value);

            return false;
        }

        __builtin_memset(stack.value, kernel_stack_fill, kernel_stack_bytes);

        _kernel_stack              = stack.value;
        _kernel_stack_size         = kernel_stack_bytes;
        _kernel_stack_high_water   = 0;
        _kernel_stack_sample_count = 0;
        _kernel_stack_scan_offset  = _kernel_stack_size;
        _kernel_stack_top =
            static_cast<u64>(reinterpret_cast<usz>(_kernel_stack)) + _kernel_stack_size;

        return true;
    }

    void thread::release_kernel_stack() {
        // Lifetime invariant: a live thread's kernel stack may only go away
        // when no trap frame points into it.  A dead thread is different - it
        // exited without unwinding and its frames are abandoned with it - so
        // only a context that can still resume is checked.  A trap (not
        // kpanic) keeps this file linkable in host tests without the logging
        // stack; the exception report names the faulting pc (astiakrn#690).
        if (_context != nullptr && state() != thread_state::dead &&
            arch::context_saved_trap_depth != nullptr &&
            arch::context_saved_trap_depth(_context) != 0)
            __builtin_trap();

        mm::heap::free(_kernel_stack);

        _kernel_stack              = nullptr;
        _kernel_stack_size         = 0;
        _kernel_stack_high_water   = 0;
        _kernel_stack_sample_count = 0;
        _kernel_stack_scan_offset  = 0;
        _kernel_stack_top          = 0;
    }

    bool thread::prepare_kernel(kernel_entry entry, void* argument) {
        if (!allocate_kernel_stack())
            return false;

        _entry_function = entry;
        _entry_argument = argument;

        if (!arch::context_prepare_kernel(
                _context, _kernel_stack_top & ~u64{thread_stack_alignment_mask},
                reinterpret_cast<u64>(&thread_trampoline))) {
            release_kernel_stack();

            return false;
        }

        return true;
    }

    bool thread::prepare_user(u64 entry, u64 user_stack_top, u64 fs_base) {
        if (!allocate_kernel_stack())
            return false;

        _user_stack_top = user_stack_top;

        if (!arch::context_prepare_user(_context, _kernel_stack_top, _user_stack_top,
                                        entry, fs_base)) {
            release_kernel_stack();

            return false;
        }

#if defined(__mips__)
        astia_mips_thread_prepare_snapshot[0] = 1;
        astia_mips_thread_prepare_snapshot[1] = static_cast<u32>(entry);
        astia_mips_thread_prepare_snapshot[2] =
            static_cast<u32>(reinterpret_cast<usz>(_context));
        astia_mips_thread_prepare_snapshot[3] = static_cast<u32>(_kernel_stack_top);
        astia_mips_thread_prepare_snapshot[4] = static_cast<u32>(_user_stack_top);
#endif

        return true;
    }

    bool thread::prepare_user_start(u64 entry, u64 user_stack_top, u64 fs_base,
                                    u64 argument0, u64 argument1) {
        if (!allocate_kernel_stack())
            return false;

        _user_stack_top = user_stack_top;

        if (!arch::context_prepare_user_start(_context, _kernel_stack_top,
                                              _user_stack_top, entry, fs_base, argument0,
                                              argument1)) {
            release_kernel_stack();

            return false;
        }

#if defined(__mips__)
        astia_mips_thread_prepare_snapshot[0] = 2;
        astia_mips_thread_prepare_snapshot[1] = static_cast<u32>(entry);
        astia_mips_thread_prepare_snapshot[2] =
            static_cast<u32>(reinterpret_cast<usz>(_context));
        astia_mips_thread_prepare_snapshot[3] = static_cast<u32>(_kernel_stack_top);
        astia_mips_thread_prepare_snapshot[4] = static_cast<u32>(_user_stack_top);
#endif

        return true;
    }

    bool thread::prepare_fork_user(const arch::user_context& uctx) {
        if (!allocate_kernel_stack())
            return false;

        _user_stack_top = uctx.stack_pointer();

        user_stack_metadata_unsupported();

        if (!arch::context_prepare_fork(_context, _kernel_stack_top, &uctx)) {
            release_kernel_stack();

            return false;
        }

        return true;
    }

    void thread::run_entry() {
        if (_entry_function != nullptr)
            _entry_function(_entry_argument);
    }

    void thread::finish() {
        // Once marked dead this thread is intentionally never re-enqueued.
        // Keep interrupts masked until its joiner/parent is woken and the
        // final scheduler switch is committed; otherwise a timer can park
        // this dead context before wake(_joiner) and lose the wakeup forever.
        arch::cpu::nointerrupts();

        if constexpr (arch::context_abandon_needed) {
            // This thread exits from inside its trap, so its last switch-out
            // saved a non-zero depth.  It will never resume: abandon the saved
            // value so the stack-lifetime assertion in context_destroy remains
            // valid.
            arch::context_abandon(_context);
        }

        state(thread_state::dead);

        {
            arch::interrupt_spinlock_guard guard(_wait_lock);

            _async_wait_handle = {};
        }

        if (_owner != nullptr) {
            _owner->remove_waiter(this);
            _owner->remove_signal_waiter(this);
        }

        if (_owner != nullptr) {
            const bool owner_reaped = _owner->thread_exited(
                this, static_cast<i32>(reinterpret_cast<usz>(_result)));

            // A detached thread with nobody to join it has no owner for
            // its destruction: the process's owning reference would
            // otherwise leak.  Hand it to the deferred reaper — we are
            // still running on this thread's own kernel stack, so it
            // must not be destroyed right here.
            thread*                 joiner = nullptr;
            std::coroutine_handle<> join_handle{};

            bool reclaim = false;

            {
                arch::interrupt_spinlock_guard guard(_lifecycle_lock);

                join_handle        = _async_join_handle;
                _async_join_handle = {};
                joiner             = _joiner;
                reclaim            = joiner == nullptr && detached();
            }

            if (join_handle.address() != nullptr && joiner != nullptr) {
                joiner->request_resume(join_handle);
                (void) scheduler::wake(joiner);
            }

            if (reclaim && !owner_reaped)
                defer_dead_thread(_owner->take_thread(this));
        }
        else {
            thread*                 joiner = nullptr;
            std::coroutine_handle<> join_handle{};

            {
                arch::interrupt_spinlock_guard guard(_lifecycle_lock);

                join_handle        = _async_join_handle;
                _async_join_handle = {};
                joiner             = _joiner;
            }

            if (join_handle.address() != nullptr && joiner != nullptr) {
                joiner->request_resume(join_handle);
                (void) scheduler::wake(joiner);
            }
        }

        scheduler::yield();

        while (true) {
            arch::cpu::halt();
        }
    }

    bool thread::wake_join_for_cancellation() {
        arch::interrupt_guard gate;
        thread*               target =
            astia::atomic_ref<thread*>(_joining).load(astia::memory_order::acquire);
        if (target == nullptr)
            return false;

        std::coroutine_handle<> continuation{};

        {
            arch::interrupt_spinlock_guard target_guard(target->_lifecycle_lock);

            if (astia::atomic_ref<thread*>(_joining).load(astia::memory_order::acquire) !=
                target)
                return false;

            astia::atomic_ref<bool>(_join_cancel_wakeup)
                .store(true, astia::memory_order::release);

            continuation               = target->_async_join_handle;
            target->_async_join_handle = {};
        }

        if (continuation)
            request_resume(continuation);

        if (state() == thread_state::blocked)
            (void) scheduler::wake(this);

        return true;
    }

    bool thread::arm_join(std::coroutine_handle<> continuation) {
        arch::interrupt_spinlock_guard guard(_lifecycle_lock);

        if (state() == thread_state::dead)
            return false;

        _async_join_handle = continuation;

        return true;
    }

    bool thread::arm_wait(std::coroutine_handle<> continuation,
                          bool                    honour_cancellation) {
        arch::interrupt_spinlock_guard wait_guard(_wait_lock);

        // A wake that landed before the arm has nobody to hand its
        // continuation to: wake_wait() recorded it in _wait_wake_pending.
        // Refuse this park and consume the record, or the caller would
        // suspend with the wake already spent and never resume.
        if (_wait_wake_pending) {
            _wait_wake_pending = false;

            return false;
        }

        if (honour_cancellation && cancellation_pending())
            return false;

        _async_wait_handle = continuation;

        arch::interrupt_spinlock_guard park_guard(_resume_lock);

        // Re-check under the park lock: a cancellation that lands after the
        // first check is either seen here (withdraw the continuation) or
        // arrives after the park is committed and wakes the thread.
        if (honour_cancellation && cancellation_pending()) {
            _async_wait_handle = {};

            return false;
        }

        // A continuation already queued for this thread (a wake that landed
        // between the caller's last drain and this arm) must not be stranded
        // behind a park: the only drain point is the wait_park loop, which
        // the futex/signal paths do not go through.  Refuse and let the
        // caller continue; the queued continuation stays owned by its
        // originator and is drained at the next wait_park, exactly like
        // park_unless_woken() and arm_park_unless_cancelled() (#1155).
        if (_pending_resume_count != 0) {
            _async_wait_handle = {};

            return false;
        }

        return true;
    }

    bool thread::arm_park_unless_cancelled(std::coroutine_handle<> continuation) {
        arch::interrupt_spinlock_guard wait_guard(_wait_lock);

        // A refused park means this thread keeps running: the caller may have
        // marked it blocked before the scan, so every refusal restores the
        // running state.  Leaving it blocked would hand the scheduler a
        // running thread it believes is parked.
        auto refuse = [this]() {
            state(thread_state::running);

            return false;
        };

        if (cancellation_pending())
            return refuse();

        if (_wait_wake_pending) {
            _wait_wake_pending = false;

            return refuse();
        }

        _async_wait_handle = continuation;

        // Re-check under the park lock: a cancellation that lands after the
        // first check either sees this thread parked (and wakes it) or is seen
        // here, in which case the continuation is withdrawn and no park
        // happens.
        arch::interrupt_spinlock_guard park_guard(_resume_lock);

        if (cancellation_pending()) {
            _async_wait_handle = {};

            return refuse();
        }

        // A continuation already queued for this thread (a wake that landed
        // between the caller's last drain and this arm) must not be stranded
        // behind a park: refuse and let the caller drain it, exactly like
        // park_unless_woken() does for the generic wait.
        if (_pending_resume_count != 0) {
            _async_wait_handle = {};

            return refuse();
        }

        state(thread_state::blocked);

        _parked = true;

        return true;
    }

    bool thread::request_cancellation() {
        arch::interrupt_spinlock_guard guard(_resume_lock);

        astia::atomic_ref<u8>(_cancellation_pending)
            .store(1, astia::memory_order::release);

        return state() == thread_state::blocked;
    }

    bool thread::parked() {
        arch::interrupt_spinlock_guard guard(_resume_lock);

        return _parked;
    }

    void thread::clear_parked() {
        arch::interrupt_spinlock_guard guard(_resume_lock);

        _parked = false;
    }

    bool thread::has_pending_resume() {
        arch::interrupt_spinlock_guard guard(_resume_lock);

        return _pending_resume_count != 0;
    }

    bool thread::wake_wait() {
        std::coroutine_handle<> continuation{};

        {
            arch::interrupt_spinlock_guard guard(_wait_lock);

            continuation       = _async_wait_handle;
            _async_wait_handle = {};
            _wait_wake_pending = !continuation.address();
        }

        if (!continuation.address())
            return false;

        request_resume(continuation);

        return true;
    }

    bool thread::park_unless_woken(bool honour_cancellation) {
        arch::interrupt_spinlock_guard guard(_resume_lock);

        if (_pending_resume_count != 0 || (honour_cancellation && cancellation_pending()))
            return false;

        state(thread_state::blocked);

        _parked = true;

        return true;
    }

    void thread::request_resume(std::coroutine_handle<> continuation) {
        if (!continuation)
            return;

        arch::interrupt_spinlock_guard guard(_resume_lock);

        if (_pending_resume_count < 2)
            _pending_resume[_pending_resume_count++] = continuation;
    }

    void thread::resume_pending() {
        std::coroutine_handle<> pending[2]{};

        u32 count = 0;

        {
            arch::interrupt_spinlock_guard guard(_resume_lock);

            count = _pending_resume_count;

            for (u32 i = 0; i < count; ++i) {
                pending[i] = _pending_resume[i];
            }

            _pending_resume_count = 0;
            _parked               = false;
        }

        for (u32 i = 0; i < count; ++i) {
            if (pending[i])
                astia::core::detail::resume_coroutine_root(pending[i]);
        }
    }

    core::task<long> thread::join(void** result) {
        thread* current = proc::current_thread();
        if (current == nullptr)
            co_return -ESRCH;

        if (current == this)
            co_return -EDEADLK;

        {
            arch::interrupt_spinlock_guard guard(_lifecycle_lock);

            if (detached() || _joiner != nullptr)
                co_return -EINVAL;

            _joiner = current;

            astia::atomic_ref<thread*>(current->_joining)
                .store(this, astia::memory_order::release);
        }

        struct join_awaiter {
            thread& owner;

            bool await_ready() const {
                return false;
            }

            bool await_suspend(std::coroutine_handle<> continuation) {
                return owner.arm_join(continuation);
            }

            void await_resume() {}
        } wait{*this};

        (void) co_await wait;

        if (astia::atomic_ref<bool>(current->_join_cancel_wakeup)
                .exchange(false, astia::memory_order::acq_rel)) {
            arch::interrupt_spinlock_guard guard(_lifecycle_lock);

            if (_joiner == current)
                _joiner = nullptr;

            astia::atomic_ref<thread*>(current->_joining)
                .store(static_cast<thread*>(nullptr), astia::memory_order::release);

            co_return -EINTR;
        }

        if (result != nullptr)
            *result = _result;

        astia::atomic_ref<thread*>(current->_joining)
            .store(static_cast<thread*>(nullptr), astia::memory_order::release);

        if (_owner != nullptr)
            _owner->release_thread_stack(this);

        if (_owner != nullptr)
            defer_dead_thread(_owner->take_thread(this));

        co_return 0;
    }

    long thread::detach() {
        bool dead = false;

        {
            arch::interrupt_spinlock_guard guard(_lifecycle_lock);

            if (detached() || _joiner != nullptr)
                return -EINVAL;

            astia::atomic_ref<u8>(_detached).store(1, astia::memory_order::release);

            dead = state() == thread_state::dead;
        }

        // A fire-and-forget kernel thread can finish before its creator gets
        // to detach it (especially when it is queued on another CPU).  Its
        // stack is no longer active in this case, so move the process-owned
        // reference to the deferred reaper just as finish() would have done.
        if (dead && _owner != nullptr) {
            _owner->release_thread_stack(this);
            defer_dead_thread(_owner->take_thread(this));
        }

        return 0;
    }

    void thread::exit(void* result) {
        _result = result;

        finish();

        while (true) {
            arch::cpu::halt();
        }
    }

    cpu_usage sum_cpu_usage(thread* const* threads, u32 count) {
        cpu_usage total{};

        if (threads == nullptr)
            return total;

        for (u32 i = 0; i < count; ++i) {
            thread* value = threads[i];
            if (value == nullptr)
                continue;

            total.user_ticks += value->user_ticks();
            total.system_ticks += value->system_ticks();
        }

        return total;
    }
} // namespace astia::proc
