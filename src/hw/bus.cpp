#include <astia/di/context.hpp>
#include <astia/hw/bus.hpp>

namespace astia::hw {
    bus& core_bus() {
        return di::current().resolve<bus_topology>()->core;
    }

    bus& pci_bus() {
        return di::current().resolve<bus_topology>()->pci_bus();
    }

    bus& platform_bus() {
        return di::current().resolve<bus_topology>()->platform_bus();
    }
} // namespace astia::hw
