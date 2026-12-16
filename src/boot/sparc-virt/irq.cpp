#include "irq.hpp"

#include "board.hpp"
#include "intc.hpp"
#include "timer.hpp"

// Tick storage owned by the assembly interrupt entry.
extern "C" {
extern volatile astia::u32 astia_sparc_timer_ticks;
extern volatile astia::u32 astia_sparc_timer_target;
}

namespace astia::boot::sparc::virt::irq {
    namespace {
        namespace platform = astia::plat::sparc_virt;

        // 10 ms at one 500 ns counter period.
        constexpr u32 timer_interval_ms = 10;
    } // namespace

    void start_timer(u32 ticks_wanted) {
        astia_sparc_timer_ticks  = 0;
        astia_sparc_timer_target = ticks_wanted;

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
        return astia_sparc_timer_ticks;
    }
} // namespace astia::boot::sparc::virt::irq
