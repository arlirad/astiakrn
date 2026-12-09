#pragma once

#include <astia/common.hpp>
#include <astia/hw/bus.hpp>
#include <astia/hw/node.hpp>

namespace astia::dev {
    class irq;
} // namespace astia::dev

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

        /// Interrupt handle of this device, or nullptr when the bus or the
        /// function exposes none.  This is only the handle: the polymorphic
        /// irq() lives on dev::irqable, which the driver implements.
        dev::irq* irq_handle() const {
            return _irq;
        }

        void attach_irq(dev::irq* value) const {
            _irq = value;
        }

        private:
        mutable dev::irq* _irq = nullptr;
    };

    using device_info = device;
} // namespace astia::hw
