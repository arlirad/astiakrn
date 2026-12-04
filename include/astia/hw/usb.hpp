#pragma once

#include <astia/hw/bus.hpp>
#include <astia/hw/device.hpp>
#include <astia/mm/shptr.hpp>

namespace astia::hw {
    /// A device enumerated on the shared USB bus.  The object lives in kernel
    /// text so it can outlive a module unload; loadable modules create one
    /// through the factory below rather than constructing it themselves.
    class usb_device final : public device {
        public:
        usb_device(const char* name, u32 identity) : device(name), _identity(identity) {}

        ~usb_device() override = default;

        bus_kind bus() const override {
            return bus_kind::usb;
        }

        bool equals(const device& other) const override {
            return this == &other;
        }

        u32 identity() const {
            return _identity;
        }

        private:
        u32 _identity;
    };

    mm::shptr<usb_device> make_usb_device(const char* name, u32 identity);
} // namespace astia::hw
