#include <astia/hw/usb.hpp>
#include <astia/mm/share.hpp>

namespace astia::hw {
    const void* usb_function::tag() {
        static const int marker = 0;

        return &marker;
    }

    mm::shptr<usb_device> make_usb_device(const char* name, u32 identity) {
        return mm::share<usb_device>(name, identity);
    }

    mm::shptr<usb_function> make_usb_function(const char* name, u32 identity,
                                              usb_function_kind kind) {
        return mm::share<usb_function>(name, identity, kind);
    }
} // namespace astia::hw
