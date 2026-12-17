#pragma once

#include <astia/arch/timer_source.hpp>
#include <astia/common.hpp>

// Platform timer for the ARMv7-A port.
//
// The ARM generic timer is an optional ARMv7-A extension: Cortex-A15
// implements it, the Allwinner A10's Cortex-A8 does not.  The arch therefore
// never executes CNTFRQ/CNTPCT itself; platform code installs a descriptor
// from <astia/arch/timer_source.hpp> before any clock read or
// init_interrupts(), and the descriptor's callbacks reach the hardware that
// actually exists (the generic timer on virt, the A10 PIT on sun4i).
//
// The periodic tick uses arm() both to start and to reload, so an arm
// callback must leave its interrupt enabled; a read-to-ack source puts the
// status clear in ack (the policy calls it before arm).  Routing the line
// through the interrupt controller (GICv2 PPI 30 on virt, INTC IRQ 22 for the
// A10 PIT) stays with the platform and boot code.
namespace astia::arch::armv7::timer {
    /// Install the platform timer source.  The descriptor is copied; its
    /// context and callbacks stay owned by the platform.  A source without a
    /// frequency or counter is rejected and the previous one kept.
    bool install_source(const astia::arch::timers::timer_source& descriptor);

    /// The installed source, zeroed when none is registered.
    const astia::arch::timers::timer_source& source();

    /// True when a source with a frequency and counter is installed.
    bool available();

    /// Monotonic counter value in source units; 0 when unavailable.
    u64 count();

    /// Counter frequency in Hz; 0 when unavailable.
    u32 frequency();

    /// Arm the one-shot for `relative_ticks` from now, clamped to the
    /// source's safe interval.  False when there is no one-shot or no
    /// ticks were requested.
    bool arm(u64 relative_ticks);

    /// Invoke the registered scheduler tick hook.  A platform timer IRQ
    /// handler calls this after acknowledging its source, with interrupts
    /// masked; `from_user` says whether the interrupted context was a
    /// userspace thread (the scheduler splits CPU accounting on it).
    void notify_timer_tick(bool from_user);
} // namespace astia::arch::armv7::timer
