#include "irq.hpp"

#include "arch/sparc/intc.hpp"
#include "arch/sparc/power.hpp"
#include "arch/sparc/timer.hpp"
#include "board.hpp"
#include "emergency_console.hpp"
#include "lance.hpp"

// Implemented by the generic arch timer (arch/sparc/port.cpp) when the
// generic kernel graph is linked; the bring-up stage has no timer source.
extern "C" void astia_sparc_timer_interrupt(void) __attribute__((weak));

namespace astia::boot::sparc::sun4m::irq {
    namespace {
        namespace platform = astia::plat::sparc_sun4m;

        // The boot step and the arch timer share one interval constant.
        constexpr u32 timer_interval_ms = platform::timer::interrupt_interval_ms;
        constexpr u32 cpu_timer_pil     = 14;

        volatile u32 delivered = 0;
        // The early-boot timer proof arms a finite budget with start_timer();
        // the generic kernel never does and expects the tick to keep running,
        // so the default is "no budget".
        u32 wanted = ~0u;
    } // namespace

    void dispatch(u32 level) {
        if (level == platform::timer_pil) {
            auto* limit = reinterpret_cast<volatile u32*>(
                static_cast<usz>(platform::system_timer_base));

            // Reading the limit clears the condition.
            const u32 value = *limit;

            delivered = delivered + 1;

            // The generic image owns the timer through the shared source:
            // it accounts the period, services the expired event and always
            // reinstates the periodic deadline.
            if (astia_sparc_timer_interrupt != nullptr) {
                astia_sparc_timer_interrupt();

                return;
            }

            // Early-boot proof: re-arm while the budget lasts, then close the
            // source.  Re-arming restarts the interval.
            if (delivered < wanted)
                *limit = value;
            else
                *reinterpret_cast<volatile u32*>(static_cast<usz>(
                    platform::interrupt_master_base + platform::intc::disable_offset)) =
                    1u << platform::timer_irq_bit;

            return;
        }

        if (level == cpu_timer_pil) {
            // Per-CPU timer left running by the firmware: acknowledge it.
            (void) *reinterpret_cast<volatile u32*>(
                static_cast<usz>(platform::cpu_timer_base));

            return;
        }

        // Device sources route through the Slavio master controller; the
        // platform driver owning a source installs a handler there.
        if (platform::intc::dispatch_level(level))
            return;

        emergency::put_text("\nASTIA SPARC SUN4M BOOT: IRQ UNEXPECTED level=0x");
        emergency::put_hex(level);
        emergency::put_text("\nASTIA SPARC SUN4M BOOT: IRQ HALT\n");

        astia::plat::sparc_sun4m::power::power_down();
    }

    void start_timer(u32 ticks_wanted) {
        delivered = 0;
        wanted    = ticks_wanted;

        // The firmware leaves the per-CPU timer asserting its level-14
        // input.  Reading the limit register acknowledges it.
        platform::timer::read_limit(platform::cpu_timer_base);

        // Mask every source, then route only the timer through this CPU.
        // Bit 31 of the master register is a global disable, not a source,
        // so it is left alone.
        platform::intc::disable(platform::interrupt_master_base, 0x7fffffffu);
        platform::intc::set_target_cpu(platform::interrupt_master_base, 0);
        platform::timer::set_limit(
            platform::system_timer_base,
            platform::timer::limit_for_milliseconds(timer_interval_ms));
        platform::intc::enable(platform::interrupt_master_base,
                               1u << platform::timer_irq_bit);
    }

    void stop_timer() {
        platform::intc::disable(platform::interrupt_master_base,
                                1u << platform::timer_irq_bit);
        platform::timer::set_limit(platform::system_timer_base, 0);
    }

    u32 timer_ticks() {
        return delivered;
    }
} // namespace astia::boot::sparc::sun4m::irq
