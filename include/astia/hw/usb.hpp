#pragma once

#include <astia/common.hpp>
#include <astia/hw/bus.hpp>
#include <astia/hw/device.hpp>
#include <astia/mm/shptr.hpp>

namespace astia::hw {
    /// A device enumerated on the shared USB bus.  The object lives in kernel
    /// text so it can outlive a module unload; loadable modules create one
    /// through the factory below rather than constructing it themselves.
    ///
    /// The ids are the device descriptor's.  `describe` publishes them as
    /// vendor/device/class/subclass/prog-if - the same attribute names the
    /// function node uses for its *interface* descriptor, exactly as USB
    /// itself defines a device class and an interface class separately.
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

        void describe(device_attribute_sink& sink) const override;

        u16 vendor_id       = 0;
        u16 product_id      = 0;
        u8  device_class    = 0;
        u8  device_subclass = 0;
        u8  device_protocol = 0;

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

    /// Endpoint transfer type, as encoded in the endpoint descriptor's
    /// attributes (USB 2.0 table 9-13).
    enum class usb_transfer_type : u8 {
        control     = 0,
        isochronous = 1,
        bulk        = 2,
        interrupt   = 3,
    };

    enum class usb_direction : u8 {
        out = 0,
        in  = 1,
    };

    /// One endpoint of the function's active interface, decoded from its
    /// endpoint descriptor.  `address` is the wire address: the endpoint
    /// number in bits 3:0 and the direction in bit 7.
    struct usb_endpoint_info {
        u8                address    = 0;
        usb_transfer_type type       = usb_transfer_type::bulk;
        usb_direction     direction  = usb_direction::out;
        u16               max_packet = 0;
        u8                interval   = 0;
    };

    /// Setup stage of a control transfer, in USB wire order.
    struct usb_setup {
        u8  request_type = 0;
        u8  request      = 0;
        u16 value        = 0;
        u16 index        = 0;
        u16 length       = 0;
    };

    /// Host side of one enumerated function.  The controller that enumerated
    /// the device implements it and the function node carries a pointer, so
    /// a class driver outside the USB module (a WLAN driver, for example)
    /// can run transfers without seeing controller internals.
    ///
    /// Ownership and lifetime:
    /// - The controller owns the object.  It stays valid from the moment the
    ///   function node is published until the controller detaches the
    ///   function, which is after the bound driver's remove() returned.  A
    ///   driver may use it for the whole binding but must not keep the
    ///   pointer past remove().
    /// - The function node is republished for every enumeration, so nothing
    ///   (endpoint list included) may be cached across bindings.
    ///
    /// Transfers:
    /// - They are synchronous, run in the caller's thread and may block; do
    ///   not call them from interrupt context.
    /// - The controller DMAs to and from `data`, so the buffer must stay
    ///   valid and DMA-visible for the whole call.  The host retains no
    ///   pointer once the call returns.  A zero-length data stage may pass
    ///   null.
    /// - The host serializes transfers internally: a concurrent call blocks
    ///   until the earlier transfer completes.  A driver must not rely on
    ///   ordering between its own calls and another driver's, though - it
    ///   owns the function for the lifetime of its binding.
    /// - They return the transferred byte count (a short transfer is
    ///   possible) or a negative errno.
    /// - `interrupt()` drives IN endpoints only.  `bulk()` takes the full
    ///   endpoint address from the descriptor, so its direction is the
    ///   descriptor's; `control()` carries the direction of its data stage.
    class usb_function_host {
        public:
        virtual ~usb_function_host() = default;

        /// Endpoints of the interface this function was published for.
        virtual usz  endpoint_count() const                               = 0;
        virtual bool endpoint_at(usz index, usb_endpoint_info& out) const = 0;

        virtual i64 control(const usb_setup& setup, void* data, usz length,
                            usb_direction direction)              = 0;
        virtual i64 bulk(u8 address, void* data, usz length)      = 0;
        virtual i64 interrupt(u8 address, void* data, usz length) = 0;
    };

    /// One function of an enumerated USB device, published below the
    /// `usb_device` node.  Class drivers bind to this node through the driver
    /// registry, so the controller does not need to know NCM from ECM or a
    /// WLAN chip from a keyboard.
    ///
    /// `context`/`argument` are opaque to the core: the enumerating module
    /// stores its own function handle there and the driver reads it back.
    /// `host` is the public transfer view of the same function and is what
    /// drivers outside the USB module use.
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

        /// Transfer view of this function, implemented by the enumerating
        /// controller.  Null when the controller publishes no host view.
        usb_function_host* host() const {
            return _host;
        }

        void host(usb_function_host* value) {
            _host = value;
        }

        /// Ids from the device descriptor, so drivers and devd can match the
        /// function without reaching into controller state.
        u16 vendor_id  = 0;
        u16 product_id = 0;

        /// Publishes bus plus the interface descriptor's class triple and the
        /// device ids.  `class`/`subclass`/`prog-if` here are the *interface*
        /// class (the device node reports the device descriptor's), which is
        /// the triple a class driver actually binds to.
        void describe(device_attribute_sink& sink) const override;

        u8 interface_class    = 0;
        u8 interface_subclass = 0;
        u8 interface_protocol = 0;

        private:
        u32                _identity;
        usb_function_kind  _kind;
        void*              _context  = nullptr;
        u64                _argument = 0;
        usb_function_host* _host     = nullptr;
    };

    mm::shptr<usb_function> make_usb_function(const char* name, u32 identity,
                                              usb_function_kind kind);
} // namespace astia::hw
