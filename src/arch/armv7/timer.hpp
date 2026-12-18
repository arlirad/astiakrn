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
// Install contract: the source is installed exactly once, from boot code,
// before init_interrupts() and before any secondary CPU runs.  There is no
// disarm and no replacement: install_source() refuses a second install, so a
// source already driving the IRQ handler can never be torn out from under it.
//
// The periodic tick uses arm() both to start and to reload, so an arm
// callback must leave its interrupt enabled; a read-to-ack source puts the
// status clear in ack (the policy calls it before arm).  arm() (with its ack)
// requires masked or exception context: the IRQ path and boot code already
// hold the gate, and the scheduler/AIO entry points mask it around the call.
// Routing the line through the interrupt controller (GICv2 PPI 30 on virt,
// INTC IRQ 22 for the A10 PIT) stays with the platform and boot code.
namespace astia::arch::armv7::timer {
    /// Install the platform timer source.  Install-once: the descriptor is
    /// copied into a static slot and published with release semantics; a
    /// second call returns false and keeps the first source.  A source
    /// without a frequency or counter is rejected without consuming the
    /// install.  Call it from boot code before init_interrupts() and before
    /// any secondary CPU runs.
    bool install_source(const astia::arch::timers::timer_source& descriptor);

    /// The installed source, zeroed when none is registered or the install
    /// has not been published yet.  It never exposes a descriptor mid-install
    /// (source() re-checks the install state with acquire semantics); callers
    /// that need callbacks should still gate on available() and re-read the
    /// source after it, since install_source() may complete concurrently.
    const astia::arch::timers::timer_source& source();

    /// True when a source with a frequency and counter is installed.
    bool available();

    /// Monotonic counter value in source units; 0 when unavailable.
    u64 count();

    /// Counter frequency in Hz; 0 when unavailable.
    u32 frequency();

    /// Arm the one-shot for `relative_ticks` from now, clamped to the
    /// source's safe interval.  False when there is no one-shot or no
    /// ticks were requested.  Must run with interrupts masked or in
    /// exception context: the source's ack() runs here when it has one.
    bool arm(u64 relative_ticks);

    /// Invoke the registered scheduler tick hook.  A platform timer IRQ
    /// handler calls this after acknowledging its source, with interrupts
    /// masked; `from_user` says whether the interrupted context was a
    /// userspace thread (the scheduler splits CPU accounting on it).
    void notify_timer_tick(bool from_user);
} // namespace astia::arch::armv7::timer
