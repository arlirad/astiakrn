#include <astia/common.hpp>
#include <astia/hw/uart16550.hpp>

#include "board.hpp"
#include "cpu.hpp"
#include "irq.hpp"
#include "timer.hpp"

namespace {
    using namespace astia;

    [[nodiscard]] const char* exception_name(u32 code) {
        switch (code) {
        case 0:
            return "interrupt";
        case 1:
            return "tlb-modify";
        case 2:
            return "tlb-load";
        case 3:
            return "tlb-store";
        case 4:
            return "address-error-load";
        case 5:
            return "address-error-store";
        case 6:
            return "instruction-bus-error";
        case 7:
            return "data-bus-error";
        case 8:
            return "syscall";
        case 9:
            return "breakpoint";
        case 10:
            return "reserved-instruction";
        case 11:
            return "coprocessor-unusable";
        case 12:
            return "overflow";
        case 13:
            return "trap";
        case 15:
            return "floating-point";
        case 22:
            return "mdmx";
        case 23:
            return "watch";
        case 24:
            return "machine-check";
        case 30:
            return "cache-error";
        }

        return "unknown";
    }
} // namespace

// Called from the arch vector entry with the saved CP0 state.  Returns non-zero
// when the exception was handled and the interrupted context can resume; zero
// makes the assembly entry halt the CPU.
extern "C" int astia_mips64_exception_entry(astia::u32 cause, astia::u64 epc,
                                            astia::u32 status) {
    using namespace astia;

    constexpr u32 cause_timer_interrupt = 1u << 15; // IP7

    if ((cause & cause_timer_interrupt) != 0) {
        boot::malta::irq::timer_ticks = boot::malta::irq::timer_ticks + 1;

        hw::uart16550 console{plat::malta::uart_base, plat::malta::uart_register_shift,
                              plat::malta::uart_access};

        console.write("irq: timer=0x");
        console.write_hex(boot::malta::irq::timer_ticks, 8);
        console.write(" count=0x");
        console.write_hex(arch::mips64::timer::count(), 8);
        console.write_line("");

        arch::mips64::timer::rearm(boot::malta::irq::timer_interval);

        return 1;
    }

    const u32 code = (cause >> 2) & 0x1f;

    hw::uart16550 console{plat::malta::uart_base, plat::malta::uart_register_shift,
                          plat::malta::uart_access};

    // Synchronous proof: a syscall returns to the instruction after it.
    // The n64 ABI carries the syscall number in v0; the full frame hand-off
    // to the generic syscall layer comes with M3.
    if (code == 8) {
        console.write("syscall: epc=0x");
        console.write_hex(epc, 16);
        console.write_line("");

        arch::mips64::cpu::set_epc(epc + 4);

        return 1;
    }

    console.write("exception: code=0x");
    console.write_hex(code, 2);
    console.write(" cause=0x");
    console.write_hex(cause, 8);
    console.write(" epc=0x");
    console.write_hex(epc, 16);
    console.write(" status=0x");
    console.write_hex(status, 8);
    console.write_line("");
    console.write("exception: ");
    console.write(exception_name(code));
    console.write_line("");
    console.write_line("ASTIA MIPS64 MALTA BOOT: EXCEPTION HALT");

    return 0;
}
