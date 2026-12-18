#include <astia/arch/cpu.hpp>
#include <astia/arch/mips/cp0.hpp>

// CPU primitives for the MIPS64 stage.  The interrupt depth is per-CPU
// (indexed by cpu::current_index()), so a trap on one CPU never masks or
// unmasks another's in_interrupt() view.  Single CPU until SMP lands.

namespace astia::arch {
    // Read by the exception entry in vectors.S: the kernel stack top of the
    // running thread, published by the scheduler on every switch.
    extern "C" u64 astia_mips64_kernel_stack_top = 0;

    // Current thread's trap nesting; context.S moves it in and out of the
    // thread context on every switch.
    extern "C" u64 astia_mips64_trap_depth = 0;

    namespace {
        volatile bool local_reschedule = false;
        volatile bool yielded          = false;
    } // namespace

    void cpu::halt() {
        __asm__ volatile("wait");
    }

    void cpu::interrupts() {
        mips::cp0::write_status(mips::cp0::read_status() |
                                mips::cp0::status_interrupt_enable);
    }

    void cpu::nointerrupts() {
        mips::cp0::write_status(mips::cp0::read_status() &
                                ~mips::cp0::status_interrupt_enable);
    }

    void cpu::relax() noexcept {
        __asm__ volatile("nop");
    }

    void cpu::flush_write_combining() noexcept {
        __asm__ volatile("sync" ::: "memory");
    }

    void cpu::store_fence() noexcept {
        __asm__ volatile("sync" ::: "memory");
    }

    void cpu::full_fence() noexcept {
        __asm__ volatile("sync" ::: "memory");
    }

    bool cpu::check_interrupts() {
        return (mips::cp0::read_status() & mips::cp0::status_interrupt_enable) != 0;
    }

    void cpu::set_kernel_stack(u64 stack_top) {
        astia_mips64_kernel_stack_top = stack_top;
    }

    void cpu::interrupt_enter() {
        astia_mips64_trap_depth = astia_mips64_trap_depth + 1;
    }

    void cpu::interrupt_exit() {
        if (astia_mips64_trap_depth != 0)
            astia_mips64_trap_depth = astia_mips64_trap_depth - 1;
    }

    bool cpu::in_interrupt() {
        return astia_mips64_trap_depth != 0;
    }

    bool cpu::consume_should_yield() {
        const bool value = yielded;

        yielded = false;

        return value;
    }

    void cpu::request_reschedule() {
        yielded = true;
    }

    void cpu::note_online(u32) {}

    void cpu::note_offline(u32) {}

    void cpu::request_local_reschedule() {
        local_reschedule = true;
    }

    bool cpu::consume_reschedule() {
        const bool value = local_reschedule;

        local_reschedule = false;

        return value;
    }

    u32 cpu::current_index() {
        return 0;
    }

    bool init_scheduler() {
        astia_mips64_trap_depth = 0;
        local_reschedule        = false;
        yielded                 = false;

        return true;
    }
} // namespace astia::arch
