#include <astia/common.hpp>

#include "board.hpp"
#include "cpu.hpp"
#include "exception.hpp"
#include "ns16550.hpp"
#include "timer.hpp"

extern "C" volatile astia::u32 astia_mips_timer_ticks = 0;

namespace {
    using namespace astia;
    using namespace astia::plat::mips_malta;
    using namespace astia::arch::mips;

    u64  console_base  = 0;
    bool console_ready = false;

    ns16550_uart ensure_console() {
        if (!console_ready) {
            ns16550_uart probed = ns16550_uart::probe();
            probed.initialize();
            console_base  = probed.base();
            console_ready = true;
        }

        return ns16550_uart{console_base};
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

        ns16550_uart console = ensure_console();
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
        ns16550_uart console = ensure_console();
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

extern "C" void astia_mips_exception_dispatch(astia::arch::mips::exception::exception_frame* frame) {
    using namespace astia::arch::mips::exception;

    const u32 cause = frame->cause;
    const u32 code  = exception_code(cause);

    if (code == exception_code_interrupt && cause_has_interrupt_pending(cause)) {
        handle_timer();
        return;
    }

    if (code == exception_code_syscall) {
        ns16550_uart console = ensure_console();
        console.write("exception: code=0x");
        console.write_hex(code, 8);
        console.write(" epc=0x");
        console.write_hex(frame->epc, 8);
        console.write(" cause=0x");
        console.write_hex(cause, 8);
        console.write_line("");

        frame->epc = frame->epc + 4;
        return;
    }

    fatal(*frame, code);
}
