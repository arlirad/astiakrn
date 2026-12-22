#pragma once

#include <astia/common.hpp>

#include "firmware.hpp"
#include "transport.hpp"

namespace astia::rtl8188cu {
    enum class loader_error : u8 {
        none,
        enable_failed,
        write_failed,
        checksum_timeout,
        ready_timeout,
    };

    const char* loader_error_name(loader_error value);

    /// Drives the MCU firmware download of the RTL8192C family: enable the
    /// download window, write the image page by page, then wait for the
    /// hardware checksum and the MCU's ready interrupt.  Sequence follows
    /// rtl92c_download_fw() and _rtl92c_fw_free_to_go() in the Linux driver.
    class firmware_loader {
        public:
        firmware_loader(register_io& io, delay& wait) : _io(io), _wait(wait) {}

        bool download(const firmware_image& image, loader_error& error);

        private:
        bool enable(bool on);
        bool write_pages(const firmware_image& image);
        bool wait_checksum();
        bool start_mcu();

        register_io& _io;
        delay&       _wait;
    };
} // namespace astia::rtl8188cu
