#include <astia/hw/usb.hpp>
#include <astia/mm/share.hpp>

namespace astia::hw {
    mm::shptr<usb_device> make_usb_device(const char* name, u32 identity) {
        return mm::share<usb_device>(name, identity);
    }
} // namespace astia::hw
