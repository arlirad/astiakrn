#include "pe.hpp"

namespace astia::uki {
    namespace {
        constexpr pe_size        dos_header_size          = 0x40;
        constexpr pe_size        dos_pe_offset            = 0x3c;
        constexpr pe_size        pe_header_min_size       = 24;
        constexpr pe_size        optional_header_min_size = 112;
        constexpr pe_size        section_header_size      = 40;
        constexpr pe_size        section_name_size        = 8;
        constexpr pe_size        optional_size_of_image   = 56;
        constexpr pe_size        optional_size_of_headers = 60;
        constexpr pe_size        optional_rva_count       = 108;
        constexpr unsigned short mz_magic                 = 0x5a4d;
        constexpr unsigned int   pe_magic                 = 0x00004550;
        constexpr unsigned short pe32_plus_magic          = 0x020b;

        template <typename value_type>
        value_type load(const pe_byte* bytes) {
            value_type value{};

            __builtin_memcpy(&value, bytes, sizeof(value));

            return value;
        }

        bool range_within(pe_size offset, pe_size size, pe_size limit) {
            return offset <= limit && size <= limit - offset;
        }

        bool name_matches(const char* name, const char* expected) {
            for (unsigned int i = 0; i < section_name_size; ++i) {
                if (name[i] != expected[i])
                    return false;

                if (expected[i] == '\0')
                    return true;
            }

            /* A name that fills all eight bytes has no NUL inside the field. */
            return expected[section_name_size] == '\0';
        }

        pe_size section_extent(const pe_byte* header) {
            const pe_size virtual_size = load<unsigned int>(header + 8);
            const pe_size raw_size     = load<unsigned int>(header + 16);

            return virtual_size > raw_size ? virtual_size : raw_size;
        }

        pe_size section_payload_size(const pe_byte* header) {
            const pe_size virtual_size = load<unsigned int>(header + 8);

            return virtual_size != 0 ? virtual_size : load<unsigned int>(header + 16);
        }
    } // namespace

    bool validate_pe_image(const void* image, pe_size image_size, pe_image& result) {
        if (image == nullptr || image_size < dos_header_size)
            return false;

        const auto* bytes = static_cast<const pe_byte*>(image);

        if (load<unsigned short>(bytes) != mz_magic)
            return false;

        const pe_size pe_offset = load<unsigned int>(bytes + dos_pe_offset);

        if (!range_within(pe_offset, pe_header_min_size, image_size))
            return false;

        const pe_byte* pe = bytes + pe_offset;

        if (load<unsigned int>(pe) != pe_magic)
            return false;

        const auto section_count        = load<unsigned short>(pe + 6);
        const auto optional_header_size = load<unsigned short>(pe + 20);

        if (section_count == 0 || optional_header_size < optional_header_min_size)
            return false;

        const pe_size optional_offset = pe_offset + pe_header_min_size;

        if (!range_within(optional_offset, optional_header_size, image_size))
            return false;

        const pe_byte* optional = bytes + optional_offset;

        if (load<unsigned short>(optional) != pe32_plus_magic)
            return false;

        const pe_size size_of_image =
            load<unsigned int>(optional + optional_size_of_image);
        const pe_size size_of_headers =
            load<unsigned int>(optional + optional_size_of_headers);
        const pe_size rva_count = load<unsigned int>(optional + optional_rva_count);

        if (size_of_image == 0 || size_of_image > image_size)
            return false;

        if (size_of_headers == 0 || size_of_headers > size_of_image)
            return false;

        if (rva_count > (optional_header_size - optional_header_min_size) / 8)
            return false;

        const pe_size table_offset = optional_offset + optional_header_size;
        const pe_size table_bytes =
            static_cast<pe_size>(section_count) * section_header_size;

        if (!range_within(table_offset, table_bytes, size_of_headers))
            return false;

        const pe_byte* table = bytes + table_offset;

        for (unsigned int index = 0; index < section_count; ++index) {
            const pe_byte* header =
                table + static_cast<pe_size>(index) * section_header_size;
            const pe_size address = load<unsigned int>(header + 12);
            const pe_size extent  = section_extent(header);

            if (extent == 0)
                return false;

            if (!range_within(address, extent, size_of_image))
                return false;
        }

        result.base          = bytes;
        result.mapped_size   = image_size;
        result.section_table = table;
        result.section_count = section_count;
        result.image_size    = size_of_image;
        result.headers_size  = size_of_headers;

        return true;
    }

    bool find_pe_section(const pe_image& image, const char* name, pe_section& section) {
        if (image.base == nullptr || image.section_table == nullptr || name == nullptr)
            return false;

        for (unsigned int index = 0; index < image.section_count; ++index) {
            const pe_byte* header =
                image.section_table + static_cast<pe_size>(index) * section_header_size;

            if (!name_matches(reinterpret_cast<const char*>(header), name))
                continue;

            const pe_size address = load<unsigned int>(header + 12);
            const pe_size extent  = section_extent(header);

            if (extent == 0 || !range_within(address, extent, image.image_size))
                return false;

            section.data = image.base + address;
            section.size = section_payload_size(header);

            return true;
        }

        return false;
    }
} // namespace astia::uki
