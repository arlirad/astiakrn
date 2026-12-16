#include <astia/common.hpp>
#include <astia/hw/uart16550.hpp>

#include "board.hpp"
#include "cpu.hpp"
#include "irq.hpp"
#include "timer.hpp"

extern "C" char __vector_table[];

namespace {
    using namespace astia;

    /// Interrupts proven before the stage reports success and halts.
    constexpr u32 proof_ticks = 5;

    [[noreturn]] void halt() {
        while (true) {
            arch::mips64::cpu::wait();
        }
    }
} // namespace

// QEMU's Malta bootloader enters with the YAMON convention: a0 argc,
// a1 argv, a2 envp, a3 memory size.
extern "C" void astia_mips64_early_main(astia::u64 argc, astia::u64 argv, astia::u64 envp,
                                        astia::u64 memsize) {
    using namespace astia;

    hw::uart16550 console{plat::malta::uart_base, plat::malta::uart_register_shift,
                          plat::malta::uart_access};

    console.initialize(plat::malta::uart_clock);

    console.write_line("ASTIA MIPS64 MALTA BOOT: EARLY STAGE");
    console.write("entry: a0=0x");
    console.write_hex(argc, 8);
    console.write(" a1=0x");
    console.write_hex(argv, 16);
    console.write(" a2=0x");
    console.write_hex(envp, 16);
    console.write(" a3=0x");
    console.write_hex(memsize, 8);
    console.write_line("");

    const u32 status = arch::mips64::cpu::status();
    const u32 ebase  = arch::mips64::cpu::ebase();

    console.write("cp0: status=0x");
    console.write_hex(status, 8);
    console.write(" ebase=0x");
    console.write_hex(ebase, 8);
    console.write(" vectors=0x");
    console.write_hex(reinterpret_cast<u64>(__vector_table), 16);
    console.write_line("");

    if ((status & ((1u << 2) | (1u << 22))) != 0) {
        console.write_line("cp0: error ERL/BEV still set");
        halt();
    }

    if (ebase != (reinterpret_cast<u64>(__vector_table) & 0xffffffffu)) {
        console.write_line("cp0: error ebase does not match the vector table");
        halt();
    }

    console.write_line("ASTIA MIPS64 MALTA BOOT: EXCEPTION VECTORS");

    arch::mips64::timer::rearm(boot::malta::irq::timer_interval);

    console.write("timer: interval=0x");
    console.write_hex(boot::malta::irq::timer_interval, 8);
    console.write(" count=0x");
    console.write_hex(arch::mips64::timer::count(), 8);
    console.write_line("");

    arch::mips64::timer::enable_interrupt();
    console.write_line("ASTIA MIPS64 MALTA BOOT: TIMER ARMED");
    arch::mips64::timer::enable();

    while (boot::malta::irq::timer_ticks < proof_ticks) {
        arch::mips64::cpu::wait();
    }

    arch::mips64::timer::disable();

    console.write("timer: delivered=0x");
    console.write_hex(boot::malta::irq::timer_ticks, 8);
    console.write(" count=0x");
    console.write_hex(arch::mips64::timer::count(), 8);
    console.write_line("");
    console.write_line("ASTIA MIPS64 MALTA BOOT: TIMER TICK OK");

    halt();
}
