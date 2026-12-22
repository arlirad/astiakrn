#include "transport.hpp"

#include "registers.hpp"

namespace astia::rtl8188cu {
    namespace {
        bool copy_out(const void* source, void* destination, usz length) {
            if (length == 0)
                return true;

            if (source == nullptr || destination == nullptr)
                return false;

            const auto* from = static_cast<const u8*>(source);
            auto*       to   = static_cast<u8*>(destination);

            for (usz index = 0; index < length; ++index) {
                to[index] = from[index];
            }

            return true;
        }
    } // namespace

    bool usb_register_io::open(astia::hw::usb_function_host& host) {
        if (_host != nullptr)
            close();

        // One page stages every request: the largest is a firmware page.
        if (!_staging.allocate(1, true))
            return false;

        _host = &host;

        return true;
    }

    void usb_register_io::close() {
        _staging.release();

        _host = nullptr;
    }

    bool usb_register_io::read(u32 address, void* data, usz length) {
        if (_host == nullptr || data == nullptr || length == 0 || length > fw_page_size)
            return false;

        const astia::hw::usb_setup setup{usb_vendor_read_type, usb_vendor_request,
                                         static_cast<u16>(address), usb_vendor_index,
                                         static_cast<u16>(length)};

        const astia::i64 result =
            _host->control(setup, _staging.data(), length, astia::hw::usb_direction::in);

        // A short read would leave the caller's value partially filled.
        if (result != static_cast<astia::i64>(length))
            return false;

        return copy_out(_staging.data(), data, length);
    }

    bool usb_register_io::write(u32 address, const void* data, usz length) {
        if (_host == nullptr || data == nullptr || length == 0 || length > fw_page_size)
            return false;

        if (!copy_out(data, _staging.data(), length))
            return false;

        const astia::hw::usb_setup setup{usb_vendor_write_type, usb_vendor_request,
                                         static_cast<u16>(address), usb_vendor_index,
                                         static_cast<u16>(length)};

        return _host->control(setup, _staging.data(), length,
                              astia::hw::usb_direction::out) ==
               static_cast<astia::i64>(length);
    }
} // namespace astia::rtl8188cu
