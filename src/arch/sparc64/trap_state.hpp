#pragma once

#include <astia/common.hpp>

// State shared with the assembly handlers in traps.S.  It is volatile because
// the handlers update it asynchronously with respect to C code, and it is
// declared once here so every translation unit agrees on the qualifiers.
extern "C" {
extern volatile astia::u64 timer_ticks;
extern volatile astia::u64 timer_interval;
extern volatile astia::u64 bad_trap_count;
extern volatile astia::u64 window_spill_count;
extern volatile astia::u64 window_fill_count;
extern volatile astia::u64 firmware_tba;
}
