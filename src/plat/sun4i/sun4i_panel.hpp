#pragma once

#include <astia/common.hpp>

namespace astia::plat::sun4i::panel {
    /// Take ownership of the panel rails: power on, backlight off, PWM
    /// configured for the panel's 12 kHz backlight.
    void prepare();

    /// Enable PWM/backlight after the raster is running.
    void enable();

    /// Backlight off and settle; call before stopping the raster.
    void backlight_off();

    /// Panel unpowered after the raster is gone.
    void disable();

    /// Brightness in percent (0..100).
    void set_backlight(u32 percent);
} // namespace astia::plat::sun4i::panel
