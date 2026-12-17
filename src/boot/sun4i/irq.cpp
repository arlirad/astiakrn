#include "irq.hpp"

#include "board.hpp"
#include "cpu.hpp"
#include "sun4i_intc.hpp"
#include "sun4i_timer.hpp"
#include "sun4i_uart.hpp"

namespace astia::boot::armv7::sun4i::irq {
    u64 timer_ticks = 0;

    namespace {
        using namespace astia::plat::sun4i;

        void handle_timer() {
            timer::clear_irq();

            ++timer_ticks;

            sun4i_uart console{uart0_base};

            console.write("irq: timer=0x");
            console.write_hex(timer0_irq, 8);
            console.write(" tick=0x");
            console.write_hex(timer_ticks, 8);
            console.write_line("");
        }

        void handle_unexpected(u32 interrupt) {
            sun4i_uart console{uart0_base};

            console.write("irq: unexpected=0x");
            console.write_hex(interrupt, 8);
            console.write_line("");

            // Mask the line so an unknown source cannot storm the CPU.
            intc::disable(interrupt);
        }
    } // namespace

    void handle(u32* frame) {
        (void) frame;

        const u32 interrupt = intc::acknowledge();

        if (interrupt == intc::spurious)
            return;

        if (interrupt == timer0_irq) {
            handle_timer();
        }
        else {
            handle_unexpected(interrupt);
        }

        intc::end(interrupt);
    }
} // namespace astia::boot::armv7::sun4i::irq

extern "C" void armv7_irq_dispatch(astia::u32* frame) {
    astia::boot::armv7::sun4i::irq::handle(frame);
}
