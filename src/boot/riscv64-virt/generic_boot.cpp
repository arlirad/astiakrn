#include <astia/arch/cpu.hpp>
#include <astia/common.hpp>
#include <astia/hw/uart16550.hpp>

#include "board.hpp"
#include "csr.hpp"
#include "plic.hpp"
#include "sbi.hpp"
#include "timer.hpp"

namespace {
    using namespace astia::plat::riscv64_virt;

    constexpr astia::u64 interrupt_bit = astia::u64{1} << 63;

    constexpr astia::u64 cause_supervisor_timer    = 5;
    constexpr astia::u64 cause_supervisor_external = 9;

    constexpr astia::u32 plic_context = 1;

    astia::hw::uart16550 console{uart_base};
    bool                 console_ready = false;

    void ensure_console() {
        if (console_ready)
            return;

        console.initialize(static_cast<astia::u32>(uart_clock));

        console_ready = true;
    }
} // namespace

// Generic RISC-V entry: OpenSBI hands over in S-mode with a0 = hart id and
// a1 = DTB.  The bring-up stage owns its own richer entry in early_main.cpp;
// this one will prepare the kernel page map and boot info, then enter the
// generic kernel.
extern "C" [[noreturn]] void astia_riscv64_early_main(astia::u64 hart_id,
                                                      astia::u64 dtb_hint) {
    (void) hart_id;
    (void) dtb_hint;

    while (true) {
        astia::arch::riscv64::csr::wait_for_interrupt();
    }
}

// S-mode trap dispatcher installed through stvec by the generic boot path.
extern "C" void riscv64_trap_dispatch(astia::u64 cause, astia::u64 epc, astia::u64 tval,
                                      astia::u64* frame) {
    (void) frame;

    if ((cause & interrupt_bit) != 0) {
        const astia::u64 code = cause & ~interrupt_bit;
        if (code == cause_supervisor_timer) {
            astia::arch::cpu::interrupt_enter();
            astia::arch::timer_dispatch();
            astia::arch::cpu::interrupt_exit();

            return;
        }

        if (code == cause_supervisor_external) {
            astia::arch::cpu::interrupt_enter();

            const astia::u32 irq =
                astia::arch::riscv64::plic::claim(plic_base, plic_context);
            if (irq != 0)
                astia::arch::riscv64::plic::complete(plic_base, plic_context, irq);

            astia::arch::cpu::interrupt_exit();

            return;
        }
    }

    ensure_console();
    console.write("exception: cause=0x");
    console.write_hex(cause, 16);
    console.write(" epc=0x");
    console.write_hex(epc, 16);
    console.write(" tval=0x");
    console.write_hex(tval, 16);
    console.write(" sstatus=0x");
    console.write_hex(astia::arch::riscv64::csr::read_sstatus(), 16);
    console.write_line("");
    console.write_line("ASTIA RISCV VIRT BOOT: EXCEPTION HALT");

    astia::arch::riscv64::sbi::shutdown();
}
