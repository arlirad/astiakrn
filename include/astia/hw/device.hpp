#pragma once

#include <astia/common.hpp>
#include <astia/hw/bus.hpp>
#include <astia/hw/node.hpp>

namespace astia::hw {
    /// A hardware device: a named topology node whose parent is normally a
    /// bus.  Drivers see this interface through the `device_info` alias.
    class device : public node {
        public:
        explicit device(const char* name = "device") : node(name) {}

        ~device() override                                 = default;
        virtual bus_kind bus() const                       = 0;
        virtual bool     equals(const device& other) const = 0;

        virtual const void* type_tag() const {
            return nullptr;
        }
    };

    using device_info = device;
} // namespace astia::hw
