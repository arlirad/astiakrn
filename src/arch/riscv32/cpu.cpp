#include <astia/arch/cpu.hpp>
#include <astia/atomic.hpp>

#include "csr.hpp"

// RISC-V 32-bit CPU primitives for the boot hart.  SMP identity (per-hart
// state through tp/sscratch) comes with the scheduler bring-up; until then
// the single boot CPU is index 0.
namespace astia::arch {
    namespace {
        constexpr u32 max_cpus    = 8;
        constexpr u32 sstatus_sie = u32{1} << 1;

        struct per_cpu_state {
            volatile u32       interrupt_depth = 0;
            astia::atomic<u32> reschedule_pending{0};
            volatile bool      should_yield     = false;
            u32                kernel_stack_top = 0;
        };

        per_cpu_state cpus[max_cpus]{};

        // Single-hart bring-up: hart 0 is the only online CPU.
        volatile u32 online_mask = 1;

        per_cpu_state& local() {
            return cpus[0];
        }
    } // namespace

    const char* machine_name() {
        return "riscv32";
    }

    namespace platform {
        u32 online_cpu_count() {
            u32 mask  = online_mask;
            u32 count = 0;

            while (mask != 0) {
                count += mask & 1u;
                mask >>= 1;
            }

            return count;
        }
    } // namespace platform

    void cpu::halt() {
        riscv32::csr::wait_for_interrupt();
    }

    void cpu::interrupts() {
        __asm__ volatile("csrs sstatus, %0" : : "r"(sstatus_sie) : "memory");
    }

    void cpu::nointerrupts() {
        __asm__ volatile("csrc sstatus, %0" : : "r"(sstatus_sie) : "memory");
    }

    void cpu::relax() noexcept {
        __asm__ volatile("nop");
    }

    void cpu::flush_write_combining() noexcept {
        __asm__ volatile("fence iorw, iorw" : : : "memory");
    }

    void cpu::store_fence() noexcept {
        __asm__ volatile("fence w, w" : : : "memory");
    }

    void cpu::full_fence() noexcept {
        __asm__ volatile("fence rw, rw" : : : "memory");
    }

    bool cpu::check_interrupts() {
        return (riscv32::csr::read_sstatus() & sstatus_sie) != 0;
    }

    void cpu::set_kernel_stack(u64 stack_top) {
        local().kernel_stack_top = static_cast<u32>(stack_top);
    }

    void cpu::interrupt_enter() {
        per_cpu_state& state = local();

        state.interrupt_depth = state.interrupt_depth + 1;
    }

    void cpu::interrupt_exit() {
        per_cpu_state& state = local();

        if (state.interrupt_depth != 0)
            state.interrupt_depth = state.interrupt_depth - 1;

        if (state.interrupt_depth == 0 &&
            state.reschedule_pending.exchange(0, memory_order::acq_rel) != 0)
            state.should_yield = true;
    }

    bool cpu::in_interrupt() {
        return local().interrupt_depth != 0;
    }

    bool cpu::consume_should_yield() {
        per_cpu_state& state = local();

        const bool value = state.should_yield;

        state.should_yield = false;

        return value;
    }

    void cpu::request_reschedule() {
        request_local_reschedule();
    }

    void cpu::note_online(u32 cpu_index) {
        if (cpu_index < 32)
            online_mask |= 1u << cpu_index;
    }

    void cpu::note_offline(u32 cpu_index) {
        if (cpu_index < 32)
            online_mask &= ~(1u << cpu_index);
    }

    void cpu::request_local_reschedule() {
        local().reschedule_pending.store(1, memory_order::release);
    }

    bool cpu::consume_reschedule() {
        return local().reschedule_pending.exchange(0, memory_order::acq_rel) != 0;
    }

    u32 cpu::current_index() {
        return 0;
    }
} // namespace astia::arch
