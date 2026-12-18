#include "timer.hpp"

#include <astia/arch/timer.hpp>

// The i686 timer source for M1 is the PIT's periodic IRQ0: the interrupt
// dispatch calls timer_tick(), and the generic clock contract reads the
// accumulated ticks.  The one-shot deadline is only recorded - the PIT
// channel that generates the tick runs in mode 3, so a deadline is released
// by the next periodic tick instead of a hardware comparator.

namespace astia::arch {
    namespace {
        u64        ticks           = 0;
        u32        tick_hz         = 0;
        u32        ns_per_tick     = 0;
        u64        armed_deadline  = 0;
        timer_hook registered_hook = nullptr;
    } // namespace

    u64 timer_ticks() {
        return ticks;
    }

    u32 timer_hz() {
        return tick_hz;
    }

    u64 timer_ns() {
        return ticks * static_cast<u64>(ns_per_tick);
    }

    u32 timer_resolution_ns() {
        return ns_per_tick;
    }

    void arm_next_event(u64 deadline_ns) {
        armed_deadline = deadline_ns;
    }

    timer_source current_timer_source() {
        return timer_source::pit;
    }

    bool register_timer_hook(timer_hook hook) {
        registered_hook = hook;

        return true;
    }
} // namespace astia::arch

namespace astia::arch::i686 {
    void timer_initialize(u32 hz) {
        ticks          = 0;
        tick_hz        = hz;
        ns_per_tick    = hz == 0 ? 0 : 1000000000u / hz;
        armed_deadline = 0;
    }

    void timer_tick(bool from_user) {
        ++ticks;

        if (armed_deadline != 0 && timer_ns() >= armed_deadline)
            armed_deadline = 0;

        if (registered_hook != nullptr)
            registered_hook(from_user);
    }

    u32 timer_ns_per_tick() {
        return ns_per_tick;
    }
} // namespace astia::arch::i686
