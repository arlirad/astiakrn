#pragma once

#include <astia/common.hpp>

namespace astia::dev {
    class console_backend;
}

// Process console for the generic kernel: bytes go to Uart4 and to the
// framebuffer text console.
namespace astia::plat::psp {
    astia::dev::console_backend* console_backend();
} // namespace astia::plat::psp
