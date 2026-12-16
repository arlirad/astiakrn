#pragma once

#include <astia/common.hpp>

// Helpers the SPARC arch contract exposes to the boot layer and the trap path.
namespace astia::arch::sparc {
    /// Advance the software tick counter and run the registered timer hook.
    /// Called from the trap dispatcher for a Slavio timer interrupt.
    void notify_timer_tick(bool from_user);

    /// Free-running Slavio system counter (31 bits plus the reached flag).
    u32 timer_counter();

    /// Enable or disable the periodic Slavio timer at the platform bases.
    void start_periodic_timer(u32 interval_ms);
    void stop_periodic_timer();
} // namespace astia::arch::sparc
