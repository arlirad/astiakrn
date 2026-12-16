#pragma once

#include "wifi.hpp"

namespace astia::wifi {
    /// A virtual radio: development and tests without hardware.
    device& simulated_device();
} // namespace astia::wifi
