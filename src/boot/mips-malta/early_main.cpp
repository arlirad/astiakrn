#include <astia/common.hpp>

#include "board.hpp"
#include "cpu.hpp"
#include "exception.hpp"
#include "malta_uart.hpp"
#include "timer.hpp"

extern "C" volatile astia::u32 astia_mips_timer_ticks;

namespace {
    using namespace astia::plat::mips_malta;

    [[noreturn]] void halt() {
        while (true) {
            astia::arch::mips::cpu::wait_instruction();
        }
    }
} // namespace

extern "C" void astia_mips_early_main(astia::u32 argc, char** argv, char** envp) {
    using namespace astia::arch::mips;

    malta_console console = malta_console::probe();

    console.initialize();

    console.write_line("ASTIA MIPS MALTA BOOT: EARLY STAGE");

    console.write("entry: argc=0x");
    console.write_hex(argc, 8);
    console.write(" argv=0x");
    console.write_hex(static_cast<astia::u32>(reinterpret_cast<astia::usz>(argv)), 8);
    console.write(" envp=0x");
    console.write_hex(static_cast<astia::u32>(reinterpret_cast<astia::usz>(envp)), 8);
    console.write_line("");

    console.write("uart: base=0x");
    console.write_hex(console.base(), 8);
    console.write(" verified=");
    console.write_hex(console.verified() ? 1u : 0u, 1);
    console.write_line("");

    const astia::u32 status = cpu::read_status();

    console.write("cp0: prid=0x");
    console.write_hex(cpu::read_prid(), 8);
    console.write(" status=0x");
    console.write_hex(status, 8);
    console.write(" count=0x");
    console.write_hex(cpu::read_count(), 8);
    console.write_line("");

    // Program EBase before clearing BEV: with BEV clear the CPU vectors
    // through EBase immediately, so it must already point at the image.
    cpu::write_ebase(exception::kernel_exception_base);
    cpu::write_cause(exception::cause_without_iv(cpu::read_cause()));
    cpu::write_status(exception::status_without_bev(status));

    console.write("cp0: bev-cleared status=0x");
    console.write_hex(cpu::read_status(), 8);
    console.write(" cause=0x");
    console.write_hex(cpu::read_cause(), 8);
    console.write(" ebase=0x");
    console.write_hex(cpu::read_ebase(), 8);
    console.write_line("");

    const astia::u32 timer_interval = 0x00030d40u;

    console.write("timer: interval=0x");
    console.write_hex(timer_interval, 8);
    console.write_line("");
    console.write_line("ASTIA MIPS MALTA BOOT: TIMER ARMED");

    timer::arm_periodic(timer_interval);

    astia::u32       spins      = 0;
    const astia::u32 spin_limit = 0x10000000u;

    while (astia_mips_timer_ticks < 5 && spins < spin_limit) {
        cpu::wait_instruction();

        spins = spins + 1;
    }

    timer::disable();

    console.write("timer: delivered=0x");
    console.write_hex(astia_mips_timer_ticks, 8);
    console.write_line("");
    if (astia_mips_timer_ticks == 5) {
        console.write_line("ASTIA MIPS MALTA BOOT: TIMER TICK OK");
    }
    else {
        console.write_line("ASTIA MIPS MALTA BOOT: TIMER TIMEOUT");
    }

    console.write_line("ASTIA MIPS MALTA BOOT: SYSCALL PROBE");
    __asm__ volatile(".set push\n\t.set mips32r2\n\tsyscall\n\t.set pop" ::: "memory");
    console.write_line("ASTIA MIPS MALTA BOOT: SYSCALL RETURNED");

    console.write_line("ASTIA MIPS MALTA BOOT: HALT");

    halt();
}
