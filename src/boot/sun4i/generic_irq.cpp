#include <astia/arch/cpu.hpp>
#include <astia/common.hpp>

#include "irq_dispatch.hpp"
#include "sun4i_intc.hpp"

// The scheduler's IRQ-exit handoff: only linked when the process layer is.
extern "C" void astia_reschedule_if_needed() __attribute__((weak));

// Arch IRQ entry for the A10: the vector stub saved the interrupted context
// and called here.  The INTC reports the acknowledged source through its
// vector register; there is no EOI register, the device clears the line.
extern "C" void armv7_irq_dispatch(astia::u32* frame) {
    (void) frame;

    astia::arch::cpu::interrupt_enter();

    const astia::u32 interrupt = astia::plat::sun4i::intc::acknowledge();

    if (interrupt != astia::plat::sun4i::intc::spurious) {
        (void) astia::arch::dispatch_irq_handler(static_cast<astia::u8>(interrupt));

        astia::plat::sun4i::intc::end(interrupt);
    }

    astia::arch::cpu::interrupt_exit();

    if (astia_reschedule_if_needed != nullptr)
        astia_reschedule_if_needed();
}
