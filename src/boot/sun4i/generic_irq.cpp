#include <astia/arch/cpu.hpp>
#include <astia/arch/exception_frame.hpp>
#include <astia/common.hpp>

#include "board.hpp"
#include "irq_dispatch.hpp"
#include "sun4i_intc.hpp"
#include "timer.hpp"

// The scheduler's IRQ-exit handoff: only linked when the process layer is.
extern "C" void astia_reschedule_if_needed() __attribute__((weak));

// Arch IRQ entry for the A10: the vector stub saved the interrupted context
// and called here.  The INTC reports the acknowledged source through its
// vector register; there is no EOI register, the device clears the line.
extern "C" void armv7_irq_dispatch(astia::u32* frame) {
    astia::arch::cpu::interrupt_enter();

    const astia::u32 interrupt = astia::plat::sun4i::intc::acknowledge();

    if (interrupt != astia::plat::sun4i::intc::spurious) {
        (void) astia::arch::dispatch_irq_handler(static_cast<astia::u8>(interrupt));

        // The PIT is the only periodic source on the A10: after its handler
        // cleared the device status, report the tick to the scheduler hook
        // (interrupts are masked here by the exception entry).
        if (interrupt == astia::plat::sun4i::timer0_irq) {
            const auto* saved =
                reinterpret_cast<const astia::arch::armv7::exception_frame*>(frame);

            const bool from_user =
                saved != nullptr && (saved->cpsr & 0x1fu) == 0x10u; // USR mode

            astia::arch::armv7::timer::notify_timer_tick(from_user);
        }

        astia::plat::sun4i::intc::end(interrupt);
    }

    astia::arch::cpu::interrupt_exit();

    if (astia_reschedule_if_needed != nullptr)
        astia_reschedule_if_needed();
}
