#pragma once

#include <astia/common.hpp>

// %tick / %tick_cmpr access for the sun4u bring-up port.  %tick counts CPU
// clocks (100 MHz in the QEMU machine); the compare register posts a
// level-14 interrupt through SOFTINT.
namespace astia::arch::sparc64::timer {
    [[nodiscard]] astia::u64 read_tick();

    /// Program the interval (in ticks) the level-14 handler re-arms with.
    void                     set_interval(astia::u64 ticks);
    [[nodiscard]] astia::u64 interval();

    /// Arm the compare register one interval from now.
    void arm();

    [[nodiscard]] astia::u64 read_compare();
    [[nodiscard]] astia::u64 read_softint();

    [[nodiscard]] astia::u64 tick_count();
    void                     reset_tick_count();

    /// Processor interrupt level: traps at level n are masked while PIL >= n.
    void set_pil(astia::u32 level);

    void enable_interrupts();
    void disable_interrupts();

    [[noreturn]] void halt();
} // namespace astia::arch::sparc64::timer
