#pragma once

#include <astia/common.hpp>

namespace astia::dev {
    class console_backend;
}

// Process-console backend for the Malta FPGA UART.  The bring-up image drives
// malta_console directly; the generic graph registers this backend so log
// output and /dev/console share one UART driver.
namespace astia::plat::mips_malta {
    astia::dev::console_backend* console_backend();
} // namespace astia::plat::mips_malta
