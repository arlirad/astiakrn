#pragma once

#include <astia/common.hpp>

// Hooks the AArch64 boot stage calls from its own interrupt paths.  They live
// in the arch port so the timer IRQ entry can tick the generic timer contract
// without exposing the port's internals.
namespace astia::arch::aarch64 {
    /// Account for one PPI 30 timer interrupt and deliver the registered
    /// arch timer hook.  Called from the timer handler before EOIR/DIR.
    void notify_timer_tick();

    /// Publish one more online CPU and return the new count.  The boot stage
    /// calls this from each secondary once its MMU, vectors, and GIC are live.
    u32 note_cpu_online();

    /// Reset the online count to the boot CPU before bringing up secondaries.
    void reset_online_cpu_count();
} // namespace astia::arch::aarch64
