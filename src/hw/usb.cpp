#include <astia/hw/usb.hpp>
#include <astia/mm/share.hpp>

namespace astia::hw {
    const void* usb_function::tag() {
        static const int marker = 0;

        return &marker;
    }

    void usb_device::describe(device_attribute_sink& sink) const {
        device::describe(sink);

        (void) sink.number("vendor", vendor_id, 4);
        (void) sink.number("device", product_id, 4);
        (void) sink.number("class", device_class, 2);
        (void) sink.number("subclass", device_subclass, 2);
        (void) sink.number("prog-if", device_protocol, 2);
    }

    void usb_function::describe(device_attribute_sink& sink) const {
        device::describe(sink);

        (void) sink.number("vendor", vendor_id, 4);
        (void) sink.number("device", product_id, 4);
        (void) sink.number("class", interface_class, 2);
        (void) sink.number("subclass", interface_subclass, 2);
        (void) sink.number("prog-if", interface_protocol, 2);
    }

    mm::shptr<usb_device> make_usb_device(const char* name, u32 identity) {
        return mm::share<usb_device>(name, identity);
    }

    mm::shptr<usb_function> make_usb_function(const char* name, u32 identity,
                                              usb_function_kind kind) {
        return mm::share<usb_function>(name, identity, kind);
    }
} // namespace astia::hw
