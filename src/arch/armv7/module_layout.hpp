#pragma once

#include <astia/common.hpp>

// 32-bit ARM branches (B/BL) reach +/-32 MiB, so a module image must be
// mapped near the kernel text: its calls into the kernel are relocated as
// plain branch immediates.  The boot memory map reserves this window, and
// module images are placed in it in identity order.
namespace astia::arch::armv7 {
    inline constexpr u64 module_window_base = 0x41000000;
    inline constexpr u64 module_window_size = 0x01000000;
} // namespace astia::arch::armv7
