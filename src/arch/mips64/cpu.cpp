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
        // Scheduling flags belong to a CPU, not a thread: a reschedule
        // request describes what the hart must do next, like riscv32's
        // per-hart reschedule_pending/should_yield.
        constexpr u32 per_cpu_slots = 64;

        struct scheduling_state {
            volatile bool local_reschedule = false;
            volatile bool yielded          = false;
        };

        scheduling_state scheduling[per_cpu_slots]{};

        scheduling_state& local_scheduling() {
            const u32 index = cpu::current_index();

            return scheduling[index < per_cpu_slots ? index : 0];
        }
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
        scheduling_state& state = local_scheduling();

        const bool value = state.yielded;

        state.yielded = false;

        return value;
    }

    void cpu::request_reschedule() {
        local_scheduling().yielded = true;
    }

    void cpu::note_online(u32) {}

    void cpu::note_offline(u32) {}

    void cpu::request_local_reschedule() {
        local_scheduling().local_reschedule = true;
    }

    bool cpu::consume_reschedule() {
        scheduling_state& state = local_scheduling();

        const bool value = state.local_reschedule;

        state.local_reschedule = false;

        return value;
    }

    u32 cpu::current_index() {
        return 0;
    }

    bool init_scheduler() {
        astia_mips64_trap_depth = 0;

        for (u32 index = 0; index < per_cpu_slots; ++index) {
            scheduling[index].local_reschedule = false;
            scheduling[index].yielded          = false;
        }

        return true;
    }
} // namespace astia::arch
