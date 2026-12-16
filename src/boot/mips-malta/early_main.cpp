#include <astia/common.hpp>

#include "board.hpp"
#include "cpu.hpp"
#include "ns16550.hpp"

namespace {
    using namespace astia::plat::mips_malta;

    [[noreturn]] void halt() {
        while (true) {
            astia::arch::mips::cpu::wait_instruction();
        }
    }
} // namespace

extern "C" void astia_mips_early_main(astia::u32 argc, char** argv, char** envp) {
    ns16550_uart console = ns16550_uart::probe();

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

    const astia::u32 status = astia::arch::mips::cpu::read_status();

    console.write("cp0: prid=0x");
    console.write_hex(astia::arch::mips::cpu::read_prid(), 8);
    console.write(" status=0x");
    console.write_hex(status, 8);
    console.write(" count=0x");
    console.write_hex(astia::arch::mips::cpu::read_count(), 8);
    console.write_line("");

    astia::arch::mips::cpu::write_status(status & ~(1u << 22));
    astia::arch::mips::cpu::write_ebase(0x80000000u);

    console.write("cp0: bev-cleared status=0x");
    console.write_hex(astia::arch::mips::cpu::read_status(), 8);
    console.write(" ebase=0x");
    console.write_hex(astia::arch::mips::cpu::read_ebase(), 8);
    console.write_line("");

    console.write_line("ASTIA MIPS MALTA BOOT: HALT");

    halt();
}
