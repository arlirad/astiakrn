#pragma once

#include <astia/common.hpp>
#include <astia/hw/node.hpp>

namespace astia::hw {
    /// Class of a bus.  The name is the instance's identity; the kind is what
    /// drivers and the topology code use to reason about the transport.
    enum class bus_kind : u8 {
        unknown,
        core,
        pci,
        usb,
        platform,
    };

    class bus final : public node {
        public:
        bus(const char* name, bus_kind kind) : node(name), _kind(kind) {}

        bus_kind kind() const {
            return _kind;
        }

        bool is_bus() const override {
            return true;
        }

        private:
        bus_kind _kind;
    };

    /// Root of the hardware topology.  PCI, USB and platform buses are its
    /// children (directly or through a controller device).
    bus& core_bus();

    /// One USB bus for every controller and device; segments share it, just
    /// like the single PCI bus.  Out of line so loadable modules and the
    /// kernel refer to the same node.
    bus& usb_bus();
} // namespace astia::hw
