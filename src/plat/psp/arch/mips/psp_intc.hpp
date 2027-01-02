#pragma once

#include <astia/common.hpp>

// The PSP interrupt controller: 64 lines in two banks, any pending and
// enabled line raises CPU interrupt IP2. jpcsp can't enable lines 0-3 and 29.
namespace astia::plat::psp::intc {
    inline constexpr u32 line_count = 64;

    void set_enabled(u32 line, bool enabled);
    bool enabled(u32 line);

    /// Lowest pending and enabled line, or line_count if none.
    u32 next_pending();
} // namespace astia::plat::psp::intc
