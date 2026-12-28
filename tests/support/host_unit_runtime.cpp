#include <astia/arch/cpu.hpp>
#include <astia/core/resume_queue.hpp>
#include <astia/di/context.hpp>
#include <astia/di/failure.hpp>

#include "di_context.hpp"

#include <coroutine>
#include <new>

// Standalone host-unit tests link no astia_test_support archive, but headers
// they include pull inline spinlock/interrupt/completion code.  Provide weak
// fallbacks so those units link; tests with their own strong host stubs keep
// overriding them.
namespace astia::di {
    __attribute__((weak)) context*        active_context = nullptr;
    __attribute__((weak)) failure_handler on_failure     = nullptr;
} // namespace astia::di

namespace {
    __attribute__((constructor(101))) void install_host_unit_di_context() {
        astia_test::install_di_context();
    }
} // namespace

namespace astia::arch {
    namespace {
        thread_local bool interrupts_open    = true;
        thread_local u32  interrupt_depth    = 0;
        thread_local bool reschedule_pending = false;
    } // namespace

    __attribute__((weak)) void cpu::halt() {}

    __attribute__((weak)) void cpu::interrupts() {
        interrupts_open = true;
    }

    __attribute__((weak)) void cpu::nointerrupts() {
        interrupts_open = false;
    }

    __attribute__((weak)) void cpu::relax() noexcept {}

    __attribute__((weak)) void cpu::flush_write_combining() noexcept {}

    __attribute__((weak)) void cpu::store_fence() noexcept {}

    __attribute__((weak)) void cpu::full_fence() noexcept {}

    __attribute__((weak)) bool cpu::check_interrupts() {
        return interrupts_open;
    }

    __attribute__((weak)) void cpu::set_kernel_stack(u64) {}

    __attribute__((weak)) void cpu::interrupt_enter() {
        ++interrupt_depth;
    }

    __attribute__((weak)) void cpu::interrupt_exit() {
        if (interrupt_depth != 0)
            --interrupt_depth;
    }

    __attribute__((weak)) bool cpu::in_interrupt() {
        return interrupt_depth != 0;
    }

    __attribute__((weak)) bool cpu::consume_should_yield() {
        return false;
    }

    __attribute__((weak)) void cpu::request_reschedule() {}

    __attribute__((weak)) void cpu::note_online(u32) {}

    __attribute__((weak)) void cpu::note_offline(u32) {}

    __attribute__((weak)) void cpu::request_local_reschedule() {
        reschedule_pending = true;
    }

    __attribute__((weak)) bool cpu::consume_reschedule() {
        const bool pending = reschedule_pending;

        reschedule_pending = false;

        return pending;
    }

    __attribute__((weak)) u32 cpu::current_index() {
        return 0;
    }
} // namespace astia::arch

namespace astia::core {
    __attribute__((weak)) void cancel_resume(std::coroutine_handle<> continuation,
                                             u64                     generation) {
        (void) generation;

        if (continuation && !continuation.done())
            continuation.resume();
    }
} // namespace astia::core
