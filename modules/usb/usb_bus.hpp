#pragma once

#include <astia/hw/bus.hpp>

namespace astia::usb {
    /// The USB module's bus node.  It is created on first use and attached to
    /// the core bus, so controller and device discovery share one topology.
    hw::bus& usb_bus();
} // namespace astia::usb
