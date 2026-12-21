#include <astia/common.hpp>
#include <astia/hw/uart16550.hpp>

#include "board.hpp"
#include "csr.hpp"
#include "irq.hpp"
#include "sbi.hpp"

namespace {
    using namespace astia::plat::riscv32_virt;

    constexpr astia::u32 interrupt_bit = astia::u32{1} << 31;

    constexpr astia::u32 cause_supervisor_software = 1;
    constexpr astia::u32 cause_supervisor_timer    = 5;
    constexpr astia::u32 cause_supervisor_external = 9;

    astia::hw::uart16550 console{uart_base};
    bool                 console_ready = false;

    void ensure_console() {
        if (console_ready)
            return;

        console.initialize(static_cast<astia::u32>(uart_clock));

        console_ready = true;
    }

    [[nodiscard]] const char* exception_name(astia::u32 cause) {
        switch (cause) {
        case 0:
            return "instruction-address-misaligned";
        case 1:
            return "instruction-access-fault";
        case 2:
            return "illegal-instruction";
        case 3:
            return "breakpoint";
        case 4:
            return "load-address-misaligned";
        case 5:
            return "load-access-fault";
        case 6:
            return "store-address-misaligned";
        case 7:
            return "store-access-fault";
        case 8:
            return "ecall-from-u-mode";
        case 9:
            return "ecall-from-s-mode";
        case 12:
            return "instruction-page-fault";
        case 13:
            return "load-page-fault";
        case 15:
            return "store-page-fault";
        default:
            return "unknown";
        }
    }

    [[nodiscard]] const char* interrupt_name(astia::u32 cause) {
        switch (cause) {
        case cause_supervisor_software:
            return "supervisor-software";
        case cause_supervisor_timer:
            return "supervisor-timer";
        case cause_supervisor_external:
            return "supervisor-external";
        default:
            return "unknown";
        }
    }
} // namespace

extern "C" void riscv32_trap_dispatch(astia::u32 cause, astia::u32 epc, astia::u32 tval,
                                      astia::u32* frame) {
    (void) frame;

    if ((cause & interrupt_bit) != 0) {
        const astia::u32 code = cause & ~interrupt_bit;
        if (code == cause_supervisor_timer) {
            astia::boot::riscv32::virt::irq::handle_timer();

            return;
        }

        if (code == cause_supervisor_external) {
            astia::boot::riscv32::virt::irq::handle_external();

            return;
        }

        ensure_console();
        console.write("exception: interrupt=");
        console.write(interrupt_name(code));
        console.write(" code=0x");
        console.write_hex(code, 8);
        console.write_line("");
    }
    else {
        ensure_console();
        console.write("exception: cause=");
        console.write(exception_name(cause));
        console.write(" code=0x");
        console.write_hex(cause, 8);
        console.write(" epc=0x");
        console.write_hex(epc, 8);
        console.write(" tval=0x");
        console.write_hex(tval, 8);
        console.write(" sstatus=0x");
        console.write_hex(astia::arch::riscv32::csr::read_sstatus(), 8);
        console.write_line("");
    }

    console.write_line("ASTIA RISCV32 VIRT BOOT: EXCEPTION HALT");

    astia::arch::riscv32::sbi::shutdown();
}
