#include <astia/arch/cpu.hpp>
#include <astia/common.hpp>

#include "gicv2.hpp"
#include "irq_dispatch.hpp"

// The scheduler's IRQ-exit handoff: only linked when the process layer is.
extern "C" void astia_reschedule_if_needed() __attribute__((weak));

// Arch IRQ entry: the vector stub saved the interrupted context and called
// here.  Acknowledge the GICv2 line, run its handler, complete it, and give
// the scheduler its single chance to switch stacks at the IRQ boundary.
extern "C" void armv7_irq_dispatch(astia::u32* frame) {
    (void) frame;

    astia::arch::cpu::interrupt_enter();

    const astia::u32 interrupt = astia::arch::armv7::gicv2::acknowledge();

    if (!astia::arch::armv7::gicv2::is_spurious(interrupt)) {
        (void) astia::arch::dispatch_irq_handler(static_cast<astia::u8>(interrupt));

        astia::arch::armv7::gicv2::end(interrupt);
    }

    astia::arch::cpu::interrupt_exit();

    if (astia_reschedule_if_needed != nullptr)
        astia_reschedule_if_needed();
}
