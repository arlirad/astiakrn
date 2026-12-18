#pragma once

#include "../../dev/console.hpp"

namespace astia::plat::pseries {
    /// Diagnostic console backend over the PAPR virtual terminal.
    astia::dev::console_backend* serial_console_backend();
} // namespace astia::plat::pseries
