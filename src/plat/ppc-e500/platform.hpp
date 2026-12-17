#pragma once

#include <astia/common.hpp>

namespace astia::plat::ppc_e500 {
    /// Effective address of the NS16550 window.  The boot stage corrects it
    /// from the device tree before the generic 16550 driver initializes.
    void set_console_base(u64 base);
} // namespace astia::plat::ppc_e500
