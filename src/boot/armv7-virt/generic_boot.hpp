#pragma once

#include <astia/boot.hpp>
#include <astia/boot/armv7/virt.hpp>

// Handoff state of the ARMv7 `virt` port.  The early entry parses the device
// tree once; the generic init graph reads the platform view and the
// bootloader-agnostic view through these accessors.
namespace astia::dev {
    class console_backend;
} // namespace astia::dev

namespace astia::boot::armv7::virt {
    /// Parsed platform handoff, valid for the life of the kernel.
    const boot_info& platform_info();

    /// Bootloader-agnostic handoff the generic init graph consumes.
    const astia::boot::boot_info& generic_info();

    /// Diagnostic serial console backend (the PL011), for the tty step.
    astia::dev::console_backend* serial_console_backend();

    /// Unmask the PL011 receive interrupts.  Called after the console IRQ
    /// route is installed.
    bool serial_console_enable_receive();

    /// PL011 interrupt body: drain the receive FIFO into the tty input path
    /// and acknowledge the level-sensitive sources.
    void serial_console_irq();
} // namespace astia::boot::armv7::virt
