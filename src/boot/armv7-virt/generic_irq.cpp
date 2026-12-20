#include <astia/arch/cpu.hpp>
#include <astia/common.hpp>

#include "../../arch/armv7/pci_intx.hpp"
#include "../../proc/proc.hpp"
#include "context.hpp"
#include "gicv2.hpp"
#include "irq_dispatch.hpp"
#include "local_interrupts.hpp"

// The scheduler's IRQ-exit handoff: only linked when the process layer is.
extern "C" void astia_reschedule_if_needed() __attribute__((weak));

// Arch IRQ entry: the vector stub saved the interrupted context and called
// here.  Acknowledge the GICv2 line, run its handler, complete it, and give
// the scheduler its single chance to switch stacks at the IRQ boundary.
extern "C" void armv7_irq_dispatch(astia::u32* frame) {
    const bool from_user = frame != nullptr && (frame[15] & 0x1fu) == 0x10u;

    astia::arch::cpu::interrupt_enter();

    // Depth covers acknowledge through EOI: a teardown may not unlink a
    // handler while this CPU can still be running it.
    astia::arch::enter_irq_dispatch();

    const astia::u32 iar       = astia::arch::armv7::gicv2::acknowledge();
    const astia::u32 interrupt = astia::arch::armv7::gicv2::intid(iar);

    if (!astia::arch::armv7::gicv2::is_spurious(interrupt)) {
        // The timer tick splits CPU accounting on the interrupted context.
        astia::arch::armv7::smp::note_irq_context(from_user);

        // One line namespace: the low eight bits of the INTID, shared by
        // the PCI INTx bridge and every other line user.  The bridge keeps
        // its own route bookkeeping and dispatches when it owns the INTID;
        // otherwise dispatch the line directly, but only when the u8 table
        // can actually name it (a wider INTID must not alias a low line).
        if (!astia::arch::armv7::dispatch_pci_intx(interrupt) && interrupt <= 0xff)
            (void) astia::arch::dispatch_irq_handler(static_cast<astia::u8>(interrupt));

        astia::arch::armv7::gicv2::end(iar);
    }

    astia::arch::leave_irq_dispatch();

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
