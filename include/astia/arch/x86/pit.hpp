#pragma once

#include <astia/common.hpp>

// PIT channel 0, shared by every x86 port: the boot time source (mode 3
// square wave -> IRQ0 at a programmed rate) and the reference clock other
// timers are calibrated against (mode 0 one-shot, polled - calibration needs
// no interrupt delivery).  The arch headers alias this namespace into their
// own (astia::arch::<arch>::pit), so callers are unchanged.

namespace astia::arch::x86::pit {
    inline constexpr u32 input_hz = 1193182; // PIT input frequency

    /// Channel 0, mode 3 (square wave): IRQ0 fires every 1/hz seconds.
    void start(u32 hz);

    /// Channel 0, mode 0 (one-shot): counts `counts` input ticks down to 0
    /// and stops; the countdown is observable with read_count().
    void start_one_shot(u32 counts);

    /// Latched read of the channel-0 counter (freeze, then read back):
    /// counts down towards 0 in one-shot mode.
    u32 read_count();
} // namespace astia::arch::x86::pit
