#include <astia/hw/bus.hpp>

namespace astia::hw {
    bus& core_bus() {
        static bus value{"core", bus_kind::core};

        return value;
    }

    bus& usb_bus() {
        static bus value{"usb", bus_kind::usb};

        if (value.parent() == nullptr)
            (void) core_bus().add_child(value);

        return value;
    }
} // namespace astia::hw
