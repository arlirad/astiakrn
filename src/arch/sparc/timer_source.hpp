#pragma once

#include <astia/arch/timer_source.hpp>
#include <astia/common.hpp>

// The Slavio system timer as a shared timer_source, plus the periodic tick
// policy built on it.
//
// The timer counts in 500 ns periods (the 31-bit counter advances by 512 per
// period).  Programming a limit resets the counter, so the arch layer keeps a
// monotonic epoch in front of the hardware value: every limit write folds the
// elapsed part of the old period into the epoch, and an interrupt folds the
// completed period in before the handler looks at the clock.
//
// The periodic tick and the one-shot event share the single comparator.  The
// tick keeps an absolute deadline, so shortening the comparator for an event
// never loses a tick: the interrupt handler always reinstates the earliest of
// the two deadlines.  arm_next_event(0) drops the event and leaves the tick
// armed.
namespace astia::arch::sparc::timer {
    enum class event : u8 {
        none,
        tick,
        deadline,
    };

    /// Install the platform source.  The first valid descriptor wins; a
    /// second install is refused (the hardware is fixed per machine).
    bool install_source(const timers::timer_source& descriptor);

    /// The installed descriptor, or a zeroed one when none is installed.
    const timers::timer_source& source();

    bool available();

    /// Descriptor for the Slavio system timer: a monotonic 2 MHz period
    /// counter with a one-shot arm on the shared comparator.
    timers::timer_source slavio_source();

    /// Start the periodic tick at `interval_ms`, routing the Slavio timer
    /// interrupt to this CPU.  Resets the monotonic clock to zero.
    bool start_periodic(u32 interval_ms);

    /// Mask the timer source and stop the comparator.  The only path that
    /// disarms the periodic tick.
    void stop_periodic();

    bool running();

    /// The programmed periodic interval, in milliseconds.
    u32 interval_ms();

    /// Account the interrupt the IRQ dispatcher just acknowledged, advance
    /// the tick phase and consume an elapsed event.  Returns what expired;
    /// `rearm()` must run after the services for the new deadlines.
    event interrupt();

    /// Program the comparator for the earliest of the next tick and the
    /// pending event.  Never disarms while the tick runs.
    void rearm();

    /// Monotonic nanoseconds at 500 ns resolution (0 before the start).
    u64 now_ns();

    /// Counter frequency of source(), in hertz.
    u32 frequency_hz();

    /// Frequency of the scheduler tick (timer_ticks()), in hertz.
    u32 tick_hz();

    u32 resolution_ns();

    /// Scheduler ticks delivered since start_periodic().
    u64 ticks();

    /// Register an absolute nanosecond deadline (0 disarms the event).  The
    /// comparator may be shortened, never stopped.
    void arm_next_event_ns(u64 deadline_ns);
} // namespace astia::arch::sparc::timer
