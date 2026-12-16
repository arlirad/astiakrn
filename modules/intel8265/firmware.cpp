#include "firmware.hpp"

namespace astia::intel8265 {
    namespace {
        // fw/file.h: struct iwl_tlv_ucode_header.
        constexpr usz header_size    = 88;
        constexpr usz magic_offset   = 4;
        constexpr usz version_offset = 72;
        constexpr usz build_offset   = 76;
        constexpr u32 magic          = 0x0a4c5749;

        // fw/file.h: enum iwl_ucode_tlv_type.
        constexpr u32 tlv_sec_rt   = 19;
        constexpr u32 tlv_sec_init = 20;
        constexpr u32 tlv_paging   = 32;

        constexpr usz tlv_header_size = 8;

        u32 read_le32(span<const u8> data, usz offset) {
            return static_cast<u32>(data[offset]) |
                   (static_cast<u32>(data[offset + 1]) << 8) |
                   (static_cast<u32>(data[offset + 2]) << 16) |
                   (static_cast<u32>(data[offset + 3]) << 24);
        }

        firmware_error add_section(firmware_image& image, span<const u8> body) {
            if (body.size() < sizeof(u32))
                return firmware_error::invalid_tlv_length;

            if (image.count == firmware_image::section_max)
                return firmware_error::section_overflow;

            firmware_section& section = image.sections[image.count++];

            section.offset = read_le32(body, 0);
            section.data =
                span<const u8>(body.data() + sizeof(u32), body.size() - sizeof(u32));

            return firmware_error::none;
        }
    } // namespace

    firmware_error parse_firmware(span<const u8> raw, firmware& out) {
        out = {};

        if (raw.size() < header_size)
            return firmware_error::too_short;

        if (read_le32(raw, magic_offset) != magic)
            return firmware_error::bad_magic;

        const u32 version = read_le32(raw, version_offset);

        out.version = version;
        out.build   = read_le32(raw, build_offset);

        usz offset = header_size;

        while (offset < raw.size()) {
            if (raw.size() - offset < tlv_header_size)
                return firmware_error::truncated_tlv;

            const u32 type   = read_le32(raw, offset);
            const u32 length = read_le32(raw, offset + sizeof(u32));

            offset += tlv_header_size;

            if (length > raw.size() - offset)
                return firmware_error::truncated_tlv;

            const span<const u8> body(raw.data() + offset, length);

            switch (type) {
            case tlv_sec_rt:
                if (const firmware_error error = add_section(out.runtime, body);
                    error != firmware_error::none)
                    return error;

                break;
            case tlv_sec_init:
                if (const firmware_error error = add_section(out.init, body);
                    error != firmware_error::none)
                    return error;

                break;
            case tlv_paging:
                if (length != sizeof(u32))
                    return firmware_error::invalid_tlv_length;

                out.paging_size = read_le32(body, 0);

                break;
            default:
                break;
            }

            const usz aligned = (static_cast<usz>(length) + 3) & ~usz{3};

            if (aligned > raw.size() - offset)
                return firmware_error::truncated_tlv;

            offset += aligned;
        }

        return firmware_error::none;
    }

    const char* firmware_error_name(firmware_error value) {
        switch (value) {
        case firmware_error::none:
            return "none";
        case firmware_error::too_short:
            return "too short";
        case firmware_error::bad_magic:
            return "bad magic";
        case firmware_error::truncated_tlv:
            return "truncated TLV";
        case firmware_error::invalid_tlv_length:
            return "invalid TLV length";
        case firmware_error::section_overflow:
            return "too many sections";
        }

        return "unknown";
    }
} // namespace astia::intel8265
