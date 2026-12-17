#pragma once

#include <astia/boot.hpp>

#include "handoff.hpp"

// Handoff state of the ARMv7 Allwinner A10 port.  The early entry parses the
// u-boot handoff once; the generic init graph reads the platform view and the
// bootloader-agnostic view through these accessors.
namespace astia::dev {
    class console_backend;
} // namespace astia::dev

namespace astia::boot::armv7::sun4i {
    /// Parsed platform handoff, valid for the life of the kernel.
    const boot_info& platform_info();

    /// Bootloader-agnostic handoff the generic init graph consumes.
    const astia::boot::boot_info& generic_info();

    /// Diagnostic serial console backend (UART0), for the tty step.
    astia::dev::console_backend* serial_console_backend();
} // namespace astia::boot::armv7::sun4i
