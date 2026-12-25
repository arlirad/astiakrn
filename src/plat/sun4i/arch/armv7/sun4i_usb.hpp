#pragma once

#include <astia/common.hpp>

// Allwinner A10 USB PHY bring-up for the EHCI/OHCI host pairs.  The PHY block
// is shared by the OTG controller and both host pairs and is programmed
// through a bit-banged register interface, so the tuning sequence has to run
// before a host controller can drive its port.
namespace astia::plat::sun4i::usb {
    /// Open the USB host clocks/resets and put PHY1/PHY2 into HCI host mode.
    /// A no-op unless ASTIA_SUN4I_USB is enabled: QEMU's cubieboard models the
    /// EHCI controllers but not the A10 USB PHY.
    void initialize();

    /// Snapshot the EHCI registers the loader left behind, before the kernel
    /// touches the controllers (bring-up comparison only).
    void capture_loader_state();

    /// Log the captured loader state next to the current one.
    void report_loader_state();
} // namespace astia::plat::sun4i::usb
