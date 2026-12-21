#include "exception.hpp"

#include <astia/common.hpp>

#include "board.hpp"
#include "cpu.hpp"
#include "malta_uart.hpp"
#include "timer.hpp"

extern "C" volatile astia::u32 astia_mips_timer_ticks = 0;

namespace {
    using namespace astia;
    using namespace astia::plat::mips_malta;
    using namespace astia::arch::mips;

    u64  console_base  = 0;
    bool console_ready = false;

    malta_console ensure_console() {
        if (!console_ready) {
            malta_console probed = malta_console::probe();

            probed.initialize();

            console_base  = probed.base();
            console_ready = true;
        }

        return malta_console{console_base};
    }

    [[noreturn]] void halt() {
        while (true) {
            cpu::wait_instruction();
        }
    }

    void handle_timer() {
        astia_mips_timer_ticks = astia_mips_timer_ticks + 1;

        const u32 tick  = astia_mips_timer_ticks;
        const u32 count = cpu::read_count();

        malta_console console = ensure_console();

        console.write("irq: timer=0x");
        console.write_hex(7u, 8);
        console.write(" tick=0x");
        console.write_hex(tick, 8);
        console.write(" count=0x");
        console.write_hex(count, 8);
        console.write_line("");

        timer::rearm();
    }

    [[noreturn]] void fatal(const exception::exception_frame& frame, u32 code) {
        malta_console console = ensure_console();

        console.write("exception: FATAL code=0x");
        console.write_hex(code, 8);
        console.write(" epc=0x");
        console.write_hex(frame.epc, 8);
        console.write(" cause=0x");
        console.write_hex(frame.cause, 8);
        console.write(" status=0x");
        console.write_hex(frame.status, 8);
        console.write(" badvaddr=0x");
        console.write_hex(frame.badvaddr, 8);
        console.write_line("");

        halt();
    }
} // namespace

extern "C" [[noreturn]] void astia_mips_exception_stack_overflow() {
    malta_console console = ensure_console();

    console.write_line("exception: EXCEPTION STACK GUARD OVERWRITTEN");
    halt();
}

extern "C" void
astia_mips_exception_dispatch(astia::arch::mips::exception::exception_frame* frame) {
    using namespace astia::arch::mips::exception;

    const u32 cause = frame->cause;
    const u32 code  = exception_code(cause);

    // Only the CP0 timer (IP7) is routed today; other pending lines need
    // their own Cause.IP masks before they can be dispatched.
    if (code == exception_code_interrupt && cause_has_interrupt_pending(cause)) {
        handle_timer();

        return;
    }

    if (code == exception_code_syscall) {
        malta_console console = ensure_console();

        console.write("exception: code=0x");
        console.write_hex(code, 8);
        console.write(" epc=0x");
        console.write_hex(frame->epc, 8);
        console.write(" cause=0x");
        console.write_hex(cause, 8);
        console.write_line("");

        // A syscall in a branch delay slot reports the branch in EPC, so the
        // return address is two instructions ahead, not one.
        frame->epc = frame->epc + (cause_has_branch_delay(cause) ? 8u : 4u);

        return;
    }

    fatal(*frame, code);
}
