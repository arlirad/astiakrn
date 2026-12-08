#include <astia/hw/bus.hpp>

namespace astia::hw {
    bus& core_bus() {
        static bus value{"core", bus_kind::core};

        return value;
    }
} // namespace astia::hw
