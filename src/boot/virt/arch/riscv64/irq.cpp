#include "irq.hpp"

#include "board.hpp"
#include "plic.hpp"
#include "timer.hpp"

namespace astia::boot::riscv64::virt::irq {
    // Written by the trap handler and polled from the WFI loop, so every access
    // must reach memory instead of a register the compiler cached.
    volatile u64 timer_ticks = 0;

    namespace {
        using namespace astia::plat::riscv64_virt;

        astia::hw::uart16550* console              = nullptr;
        u64                   timer_interval_ticks = 0;
        u64                   plic                 = plic_base;
        u32                   plic_context         = 1;
    } // namespace

    void configure(astia::hw::uart16550* output, u64 plic_base, u32 plic_context) {
        console           = output;
        irq::plic         = plic_base;
        irq::plic_context = plic_context;
    }

    void set_timer_interval(u64 ticks) {
        timer_interval_ticks = ticks;
    }

    void handle_timer() {
        // Assign rather than ++: incrementing a volatile is deprecated in C++20.
        timer_ticks = timer_ticks + 1;

        if (console != nullptr) {
            console->write("irq: timer tick=0x");
            console->write_hex(timer_ticks, 16);
            console->write_line("");
        }

        astia::arch::riscv64::timer::set_interval(timer_interval_ticks);
    }

    void handle_external() {
        const u32 interrupt = astia::arch::riscv64::plic::claim(plic, plic_context);
        if (interrupt == 0)
            return;

        if (console != nullptr) {
            console->write("irq: external=0x");
            console->write_hex(interrupt, 8);
            console->write_line("");
        }

        astia::arch::riscv64::plic::complete(plic, plic_context, interrupt);
    }
} // namespace astia::boot::riscv64::virt::irq
