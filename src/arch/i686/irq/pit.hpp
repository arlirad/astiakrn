#pragma once

#include <astia/common.hpp>

// PIT channel 0: the stage time source (mode 3 square wave -> IRQ0 at a
// programmed rate).  The i686 port of the x86_64 pit, minus the one-shot
// calibration modes the early stage does not need.

namespace astia::arch::i686::pit {
    constexpr u32 input_hz = 1193182; // PIT input frequency

    /// Channel 0, mode 3 (square wave): IRQ0 fires every 1/hz seconds.
    void start(u32 hz);

    /// Channel 0, mode 0 (one-shot): counts `counts` input ticks down
    /// to 0 and stops.
    void start_one_shot(u32 counts);

    /// Latched read of the channel-0 counter.
    u32 read_count();
} // namespace astia::arch::i686::pit
