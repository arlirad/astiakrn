#pragma once

#include <astia/boot.hpp>
#include <astia/boot/sparc/sun4m.hpp>
#include <astia/common.hpp>

namespace astia::dev {
    class console_backend;
}

// Generic-kernel early entry for the sun4m SPARC V8 port.  It takes over the
// Sun romvec handoff, installs the SRMMU identity map and the ESCC console,
// and publishes the boot info the init plan consumes.
namespace astia::boot::sparc::sun4m::early {
    /// Parse the romvec handed over in %o0, build the identity map and
    /// register the ttya console.  `debug_vector` is the firmware debug
    /// entry from %o1 (kept for the diagnostic banner).
    bool prepare(u32 romvec, u32 debug_vector);

    /// Boot info produced by prepare(); valid for the life of the kernel.
    const astia::boot::boot_info& info();

    /// Platform details parsed from the romvec device tree.
    const astia::boot::sparc::sun4m::boot_info& platform_info();

    /// The ESCC console backend registered by prepare().
    astia::dev::console_backend* serial_console_backend();

    /// Receive interrupts are not wired up on the ESCC yet: the stage has a
    /// polled transmitter only, so this reports the honest failure.
    bool serial_console_enable_receive();

    /// ESCC IRQ body.  No receive path exists yet; a spurious entry is
    /// acknowledged and ignored.
    void serial_console_irq(void* context);
} // namespace astia::boot::sparc::sun4m::early
