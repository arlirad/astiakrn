#include "firmware.hpp"

#include "registers.hpp"

namespace astia::rtl8188cu {
    namespace {
        constexpr usz header_bytes = 32;

        u16 le16(const u8* data) {
            return static_cast<u16>(static_cast<u16>(data[0]) |
                                    static_cast<u16>(static_cast<u16>(data[1]) << 8));
        }
    } // namespace

    const char* firmware_error_name(firmware_error value) {
        switch (value) {
        case firmware_error::none:
            return "none";
        case firmware_error::too_short:
            return "too-short";
        case firmware_error::empty:
            return "empty";
        case firmware_error::too_large:
            return "too-large";
        }

        return "unknown";
    }

    bool parse_firmware(span<const u8> raw, firmware_image& out, firmware_error& error) {
        out   = {};
        error = firmware_error::none;

        if (raw.size() >= header_bytes) {
            const u16 signature = le16(raw.data());

            // rtlwifi: IS_FW_HEADER_EXIST - the family lives in the top 12 bits.
            if ((signature & 0xfff0u) == 0x92c0u || (signature & 0xfff0u) == 0x88c0u) {
                out.has_header          = true;
                out.header.signature    = signature;
                out.header.version      = le16(raw.data() + 4);
                out.header.subversion   = raw.data()[6];
                out.header.ramcode_size = le16(raw.data() + 12);
                out.payload =
                    span<const u8>(raw.data() + header_bytes, raw.size() - header_bytes);
            }
        }

        if (!out.has_header)
            out.payload = raw;

        if (out.payload.empty()) {
            error = firmware_error::empty;

            return false;
        }

        if (out.payload.size() > fw_size_max) {
            error = firmware_error::too_large;
            out   = {};

            return false;
        }

        return true;
    }

    usz firmware_page_count(const firmware_image& value) {
        const usz size  = value.payload.size();
        const usz pages = (size + fw_page_size - 1) / fw_page_size;

        return pages;
    }

    span<const u8> firmware_page(const firmware_image& value, usz index) {
        const usz offset = index * fw_page_size;

        if (offset >= value.payload.size())
            return {};

        const usz remaining = value.payload.size() - offset;
        const usz length    = remaining < fw_page_size ? remaining : fw_page_size;

        return span<const u8>(value.payload.data() + offset, length);
    }
} // namespace astia::rtl8188cu
