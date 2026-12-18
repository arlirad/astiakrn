#include <astia/arch/cpu.hpp>
#include <astia/arch/mips/cp0.hpp>

// CPU primitives for the MIPS64 stage.  The interrupt depth is per-CPU
// (indexed by cpu::current_index()), so a trap on one CPU never masks or
// unmasks another's in_interrupt() view.  Single CPU until SMP lands.

namespace astia::arch {
    // Read by the exception entry in vectors.S: the kernel stack top of the
    // running thread, published by the scheduler on every switch.
    extern "C" u64 astia_mips64_kernel_stack_top = 0;

    namespace {
        constexpr u32 per_cpu_slots = 64;

        volatile u32  interrupt_depth[per_cpu_slots]{};
        volatile bool local_reschedule = false;
        volatile bool yielded          = false;

        u32 local_slot() {
            const u32 index = cpu::current_index();

            return index < per_cpu_slots ? index : 0;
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
        const u32 slot = local_slot();

        interrupt_depth[slot] = interrupt_depth[slot] + 1;
    }

    void cpu::interrupt_exit() {
        const u32 slot = local_slot();

        if (interrupt_depth[slot] != 0)
            interrupt_depth[slot] = interrupt_depth[slot] - 1;
    }

    bool cpu::in_interrupt() {
        return interrupt_depth[local_slot()] != 0;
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
        for (u32 index = 0; index < per_cpu_slots; ++index) {
            interrupt_depth[index] = 0;
        }

        local_reschedule = false;
        yielded          = false;

        return true;
    }
} // namespace astia::arch
