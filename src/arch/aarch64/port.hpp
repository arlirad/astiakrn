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

    /// Publish the calling CPU's scheduler index in TPIDR_EL1.
    void set_cpu_index(u32 index);

    /// Record a CPU's GIC affinity so IPIs can target it.
    void register_cpu(u32 index, u32 affinity);

    /// True once the boot CPU has initialized every online CPU's scheduler
    /// state; secondaries wait for it before entering their idle loops.
    bool scheduler_ready();
} // namespace astia::arch::aarch64
