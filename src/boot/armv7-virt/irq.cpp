#include "irq.hpp"

#include "board.hpp"
#include "gicv2.hpp"
#include "pl011.hpp"
#include "timer.hpp"

namespace astia::boot::armv7::virt::irq {
    u64 timer_ticks = 0;

    namespace {
        using namespace astia::plat::armv7_virt;

        pl011_uart console{pl011_base};
        bool       console_ready        = false;
        u32        timer_interval_ticks = 0;
        bool       rearm_failure_logged = false;

        void ensure_console() {
            if (console_ready)
                return;

            console.initialize(static_cast<u32>(pl011_clock));

            console_ready = true;
        }

        void handle_timer() {
            ++timer_ticks;

            ensure_console();

            console.write("irq: timer=0x");
            console.write_hex(astia::arch::armv7::gicv2::timer_irq, 8);
            console.write(" tick=0x");
            console.write_hex(timer_ticks, 8);
            console.write_line("");

            if (!astia::arch::armv7::timer::arm(timer_interval_ticks) &&
                !rearm_failure_logged) {
                rearm_failure_logged = true;

                console.write_line("irq: timer rearm failed");
            }
        }
    } // namespace

    void set_timer_interval(u32 ticks) {
        timer_interval_ticks = ticks;
    }

    void handle(u32* frame) {
        (void) frame;

        const u32 iar       = astia::arch::armv7::gicv2::acknowledge();
        const u32 interrupt = astia::arch::armv7::gicv2::intid(iar);

        if (astia::arch::armv7::gicv2::is_spurious(interrupt))
            return;

        if (interrupt == astia::arch::armv7::gicv2::timer_irq) {
            handle_timer();
        }
        else {
            ensure_console();
            console.write("irq: unexpected=0x");
            console.write_hex(interrupt, 8);
            console.write_line("");
        }

        astia::arch::armv7::gicv2::end(iar);
    }
} // namespace astia::boot::armv7::virt::irq

extern "C" void armv7_irq_dispatch(astia::u32* frame) {
    astia::boot::armv7::virt::irq::handle(frame);
}
