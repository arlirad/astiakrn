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

    /// What a device's function is, for class-driver matching.  The USB core
    /// owns the protocol details; a class driver only needs to know which
    /// family it is being asked to drive.
    enum class usb_function_kind : u8 {
        unknown,
        hid,
        network,
    };

    /// One function of an enumerated USB device, published below the
    /// `usb_device` node.  Class drivers bind to this node through the driver
    /// registry, so the controller does not need to know NCM from ECM.
    ///
    /// `context`/`argument` are opaque to the core: the enumerating module
    /// stores its own function handle there and the driver reads it back.
    class usb_function final : public device {
        public:
        usb_function(const char* name, u32 identity, usb_function_kind kind)
            : device(name), _identity(identity), _kind(kind) {}

        ~usb_function() override = default;

        bus_kind bus() const override {
            return bus_kind::usb;
        }

        bool equals(const device& other) const override {
            return this == &other;
        }

        const void* type_tag() const override {
            return tag();
        }

        /// Identity of the usb_function type; drivers compare `type_tag()`
        /// before casting a device_info down.
        static const void* tag();

        u32 identity() const {
            return _identity;
        }

        usb_function_kind kind() const {
            return _kind;
        }

        void* context() const {
            return _context;
        }

        void context(void* value) {
            _context = value;
        }

        u64 argument() const {
            return _argument;
        }

        void argument(u64 value) {
            _argument = value;
        }

        u8 interface_class    = 0;
        u8 interface_subclass = 0;
        u8 interface_protocol = 0;

        private:
        u32               _identity;
        usb_function_kind _kind;
        void*             _context  = nullptr;
        u64               _argument = 0;
    };

    mm::shptr<usb_function> make_usb_function(const char* name, u32 identity,
                                              usb_function_kind kind);
} // namespace astia::hw
