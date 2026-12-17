#pragma once

#include <astia/common.hpp>

// Internal timer service shared by the arch interrupt dispatch and the
// boot layer.  The public contract is <astia/arch/timer.hpp>.

namespace astia::arch::i686 {
    /// Record the tick frequency and reset the tick counter (IRQ0 armed).
    void timer_initialize(u32 hz);

    /// Account one delivered timer interrupt: advance the tick counter, run
    /// the registered hook, and release an armed deadline that has passed.
    void timer_tick(bool from_user);

    /// Nanoseconds one tick covers (0 before timer_initialize).
    u32 timer_ns_per_tick();
} // namespace astia::arch::i686
