#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

namespace astia::rtl8188cu {
    /// The 32-byte firmware header shared by the RTL8192C family images.
    /// Layout matches struct rtlwifi_firmware_header in the Linux driver.
    struct firmware_header {
        u16 signature    = 0;
        u16 version      = 0;
        u8  subversion   = 0;
        u16 ramcode_size = 0;
    };

    /// One validated firmware image: the payload to download plus the
    /// identity fields from its header.
    struct firmware_image {
        span<const u8>  payload{};
        firmware_header header{};
        bool            has_header = false;

        usz size() const {
            return payload.size();
        }

        bool valid() const {
            return !payload.empty();
        }
    };

    enum class firmware_error : u8 {
        none,
        too_short,
        empty,
        too_large,
    };

    const char* firmware_error_name(firmware_error value);

    /// Split the raw file into header and payload.  A header exists when the
    /// signature's low nibble matches the 92C/88C family (0x92Cx / 0x88Cx,
    /// the same test rtlwifi uses); otherwise the whole file is payload.
    /// Fails when there is nothing to download or the image exceeds the
    /// four MCU pages the RTL8192C can hold.
    bool parse_firmware(span<const u8> raw, firmware_image& out, firmware_error& error);

    /// Number of MCU pages a download writes.
    usz firmware_page_count(const firmware_image& value);

    /// One page of the payload; the last page may be short.
    span<const u8> firmware_page(const firmware_image& value, usz index);
} // namespace astia::rtl8188cu
