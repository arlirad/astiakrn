#include <astia/common.hpp>

#include "board.hpp"
#include "csr.hpp"
#include "irq.hpp"
#include "ns16550.hpp"
#include "sbi.hpp"

namespace {
    using namespace astia::plat::riscv64_virt;

    constexpr astia::u64 interrupt_bit = astia::u64{1} << 63;

    constexpr astia::u64 cause_supervisor_software = 1;
    constexpr astia::u64 cause_supervisor_timer    = 5;
    constexpr astia::u64 cause_supervisor_external = 9;

    astia::plat::riscv64_virt::ns16550_uart console{uart_base};
    bool                                    console_ready = false;

    void ensure_console() {
        if (console_ready)
            return;

        console.initialize(static_cast<astia::u32>(uart_clock));

        console_ready = true;
    }

    [[nodiscard]] const char* exception_name(astia::u64 cause) {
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

    [[nodiscard]] const char* interrupt_name(astia::u64 cause) {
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

extern "C" void riscv64_trap_dispatch(astia::u64 cause, astia::u64 epc, astia::u64 tval,
                                      astia::u64* frame) {
    (void) frame;

    if ((cause & interrupt_bit) != 0) {
        const astia::u64 code = cause & ~interrupt_bit;
        if (code == cause_supervisor_timer) {
            astia::boot::riscv64::virt::irq::handle_timer();

            return;
        }

        if (code == cause_supervisor_external) {
            astia::boot::riscv64::virt::irq::handle_external();

            return;
        }

        ensure_console();
        console.write("exception: interrupt=");
        console.write(interrupt_name(code));
        console.write(" code=0x");
        console.write_hex(code, 16);
        console.write_line("");
    }
    else {
        ensure_console();
        console.write("exception: cause=");
        console.write(exception_name(cause));
        console.write(" code=0x");
        console.write_hex(cause, 16);
        console.write(" epc=0x");
        console.write_hex(epc, 16);
        console.write(" tval=0x");
        console.write_hex(tval, 16);
        console.write(" sstatus=0x");
        console.write_hex(astia::arch::riscv64::csr::read_sstatus(), 16);
        console.write_line("");
    }

    console.write_line("ASTIA RISCV VIRT BOOT: EXCEPTION HALT");

    astia::arch::riscv64::sbi::shutdown();
}
