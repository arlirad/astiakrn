#include "allegrex.hpp"
#include "board.hpp"
#include "bringup.hpp"
#include "psp_uart.hpp"

extern "C" volatile astia::u32 astia_psp_timer_ticks  = 0;
extern "C" volatile astia::u32 astia_psp_syscall_epc  = 0;
extern "C" volatile astia::u32 astia_psp_syscall_code = 0;

namespace {
    using namespace astia;
    using namespace astia::boot::psp;
    using namespace astia::plat::psp;

    void handle_interrupt(const exception_frame& frame) {
        const u32 pending = read32(intc_base + intc_pending0);

        if ((pending & (1u << irq_systimer0)) != 0) {
            // Reading the status word acknowledges the timer interrupt.
            (void) read32(systimer0_base + systimer_status);

            astia_psp_timer_ticks = astia_psp_timer_ticks + 1;

            say("irq: systimer0 tick=0x");
            say_hex(astia_psp_timer_ticks);
            say("\n");

            return;
        }

        say("irq: unexpected pending=0x");
        say_hex(pending);
        say(" cause=0x");
        say_hex(frame.cause);
        say("\n");
        uart::debug_exit(3);
    }
} // namespace

extern "C" void astia_psp_exception_dispatch(exception_frame* frame) {
    const u32 code = cp0::exception_code(frame->cause);

    if (code == cp0::exc_interrupt) {
        handle_interrupt(*frame);

        return;
    }

    if (code == cp0::exc_syscall) {
        astia_psp_syscall_epc  = frame->epc;
        astia_psp_syscall_code = cp0::syscall_code();

        // EPC names the syscall (or the branch before it); resume after it.
        frame->epc = frame->epc + (cp0::in_delay_slot(frame->cause) ? 8u : 4u);

        return;
    }

    say("exception: FATAL code=0x");
    say_hex(code);
    say(" epc=0x");
    say_hex(frame->epc);
    say(" cause=0x");
    say_hex(frame->cause);
    say("\n");
    uart::debug_exit(2);
}
