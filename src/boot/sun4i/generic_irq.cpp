#include <astia/arch/cpu.hpp>
#include <astia/common.hpp>

#include "../../proc/proc.hpp"
#include "arch/armv7/sun4i_intc.hpp"
#include "board.hpp"
#include "context.hpp"
#include "irq_dispatch.hpp"
#include "timer.hpp"

// The scheduler's IRQ-exit handoff: only linked when the process layer is.
extern "C" void astia_reschedule_if_needed() __attribute__((weak));

// Arch IRQ entry for the A10: the vector stub saved the interrupted context
// and called here.  The INTC reports the acknowledged source through its
// vector register; there is no EOI register, the device clears the line.
extern "C" void armv7_irq_dispatch(astia::u32* frame) {
    const bool from_user = frame != nullptr && (frame[15] & 0x1fu) == 0x10u;

    astia::arch::cpu::interrupt_enter();

    const astia::u32 interrupt = astia::plat::sun4i::intc::acknowledge();

    if (interrupt != astia::plat::sun4i::intc::spurious) {
        (void) astia::arch::dispatch_irq_handler(static_cast<astia::u8>(interrupt));

        // The PIT is the only periodic source on the A10: after its handler
        // cleared the device status, report the tick to the scheduler hook
        // (interrupts are masked here by the exception entry).
        if (interrupt == astia::plat::sun4i::timer0_irq)
            astia::arch::armv7::timer::notify_timer_tick(from_user);

        astia::plat::sun4i::intc::end(interrupt);
    }

    astia::arch::cpu::interrupt_exit();

    // A reschedule here may switch to another user thread.  The interrupt
    // frame carries the shared registers but not the banked USR sp/lr, so
    // stash them in this thread's context and install them again on resume:
    // otherwise the thread returns to user mode on the other thread's
    // stack.
    auto* const self = astia::proc::current_thread();

    if (from_user && self != nullptr)
        astia::arch::context_save_user_bank(self->context());

    if (astia_reschedule_if_needed != nullptr)
        astia_reschedule_if_needed();

    if (from_user && self != nullptr)
        astia::arch::context_restore_user_bank(self->context());
}
