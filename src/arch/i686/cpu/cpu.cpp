#include <astia/arch/cpu.hpp>

// CPU primitives for the 32-bit x86 port.  M1 is single-CPU: the per-CPU state
// is plain static storage with the same shape the x86_64 port keeps in its
// %gs anchor, so moving it there later is mechanical.

namespace astia::arch {
    namespace {
        u32  interrupt_depth      = 0;
        bool should_yield         = false;
        bool reschedule_requested = false;
    } // namespace

    void cpu::halt() {
        asm volatile("hlt");
    }

    void cpu::relax() noexcept {
        asm volatile("pause" ::: "memory");
    }

    void cpu::flush_write_combining() noexcept {
        asm volatile("sfence" ::: "memory");
        asm volatile("wbinvd" ::: "memory");
    }

    void cpu::store_fence() noexcept {
        asm volatile("sfence" ::: "memory");
    }

    void cpu::full_fence() noexcept {
        asm volatile("mfence" ::: "memory");
    }

    void cpu::interrupts() {
        // "memory" so surrounding loads/stores cannot be hoisted across the
        // point interrupts become visible again.
        asm volatile("sti" ::: "memory");
    }

    void cpu::nointerrupts() {
        asm volatile("cli" ::: "memory");
    }

    bool cpu::check_interrupts() {
        u32 flags = 0;

        asm volatile("pushfl; popl %0" : "=r"(flags) : : "memory");

        return (flags & (1u << 9)) != 0; // EFLAGS.IF
    }

    void cpu::set_kernel_stack(u64 stack_top) {
        // M5: store into TSS.esp0 for the ring-3 transition.
        (void) stack_top;
    }

    void cpu::interrupt_enter() {
        ++interrupt_depth;
    }

    void cpu::interrupt_exit() {
        if (interrupt_depth != 0)
            --interrupt_depth;

        if (interrupt_depth == 0 && reschedule_requested)
            should_yield = true;
    }

    bool cpu::in_interrupt() {
        return interrupt_depth != 0;
    }

    bool cpu::consume_should_yield() {
        const bool value = should_yield;

        should_yield = false;

        return value;
    }

    void cpu::request_reschedule() {
        reschedule_requested = true;
    }

    void cpu::note_online(u32 cpu_index) {
        (void) cpu_index;
    }

    void cpu::note_offline(u32 cpu_index) {
        (void) cpu_index;
    }

    void cpu::request_local_reschedule() {
        reschedule_requested = true;
    }

    bool cpu::consume_reschedule() {
        const bool value = reschedule_requested;

        reschedule_requested = false;

        return value;
    }

    u32 cpu::current_index() {
        return 0;
    }
} // namespace astia::arch
