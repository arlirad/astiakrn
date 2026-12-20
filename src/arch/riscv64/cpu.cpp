#include <astia/arch/cpu.hpp>
#include <astia/atomic.hpp>

#include "csr.hpp"
#include "smp.hpp"

// RISC-V CPU primitives.  In S-mode tp carries this hart's per-CPU index
// (set at hart entry); the trap entry in exception.S preserves that
// invariant across U-mode, where tp is the user thread pointer.
namespace astia::arch {
    namespace {
        constexpr u64 sstatus_sie = u64{1} << 1;

        struct per_cpu_state {
            volatile u32       interrupt_depth = 0;
            astia::atomic<u32> reschedule_pending{0};
            volatile bool      should_yield     = false;
            u64                kernel_stack_top = 0;
        };

        per_cpu_state cpus[riscv64::smp::max_harts]{};

        // Hart 0 is online from boot; note_online() adds the rest.
        volatile u32 online_mask = 1;

        u32 cpu_index() {
            u64 value;

            __asm__ volatile("mv %0, tp" : "=r"(value));

            return value < riscv64::smp::max_harts ? static_cast<u32>(value) : 0;
        }

        per_cpu_state& local() {
            return cpus[cpu_index()];
        }
    } // namespace

    const char* machine_name() {
        return "riscv64";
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
        riscv64::csr::wait_for_interrupt();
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
        return (riscv64::csr::read_sstatus() & sstatus_sie) != 0;
    }

    void cpu::set_kernel_stack(u64 stack_top) {
        local().kernel_stack_top = stack_top;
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
        return cpu_index();
    }
} // namespace astia::arch
