#include "boot/efi/uki/pe.hpp"
#include "test.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace {
    using bytes = std::vector<std::uint8_t>;

    constexpr std::uint32_t default_pe_offset        = 0x40;
    constexpr std::uint32_t default_optional_size    = 0xf0;
    constexpr std::uint32_t section_header_size      = 40;
    constexpr std::uint32_t optional_header_minimum  = 112;
    constexpr std::uint32_t optional_size_of_image   = 56;
    constexpr std::uint32_t optional_size_of_headers = 60;
    constexpr std::uint32_t optional_rva_count       = 108;

    struct section_spec {
        const char*   name;
        std::uint32_t virtual_size;
        std::uint32_t virtual_address;
        std::uint32_t raw_size;
    };

    struct build_options {
        std::uint32_t mapped_size     = 0x1000;
        std::uint32_t size_of_image   = 0x1000;
        std::uint32_t size_of_headers = 0x200;
        std::uint32_t rva_count       = 16;
        std::uint32_t pe_offset       = default_pe_offset;
        std::uint16_t section_count   = 2;
        std::uint16_t optional_size   = default_optional_size;
        std::uint16_t optional_magic  = 0x020b;
        std::uint16_t dos_magic       = 0x5a4d;
        std::uint32_t pe_signature    = 0x00004550;
    };

    void put16(bytes& image, std::uint64_t offset, std::uint16_t value) {
        for (unsigned int index = 0; index < 2; ++index) {
            image[offset + index] = static_cast<std::uint8_t>(value >> (8 * index));
        }
    }

    void put32(bytes& image, std::uint64_t offset, std::uint32_t value) {
        for (unsigned int index = 0; index < 4; ++index) {
            image[offset + index] = static_cast<std::uint8_t>(value >> (8 * index));
        }
    }

    std::uint16_t get16(const std::uint8_t* bytes) {
        return static_cast<std::uint16_t>(bytes[0] |
                                          (static_cast<std::uint16_t>(bytes[1]) << 8));
    }

    std::uint32_t get32(const std::uint8_t* bytes) {
        return static_cast<std::uint32_t>(bytes[0]) |
               (static_cast<std::uint32_t>(bytes[1]) << 8) |
               (static_cast<std::uint32_t>(bytes[2]) << 16) |
               (static_cast<std::uint32_t>(bytes[3]) << 24);
    }

    bytes build_image(const build_options&             options,
                      const std::vector<section_spec>& sections) {
        const std::uint64_t table_offset =
            static_cast<std::uint64_t>(options.pe_offset) + 24 + options.optional_size;
        const std::uint64_t table_bytes =
            static_cast<std::uint64_t>(sections.size()) * section_header_size;
        const std::uint64_t needed = std::max<std::uint64_t>(
            {options.mapped_size, table_offset + table_bytes, 0x200});

        bytes image(static_cast<std::size_t>(needed), 0);

        put16(image, 0, options.dos_magic);
        put32(image, 0x3c, options.pe_offset);
        put32(image, options.pe_offset, options.pe_signature);
        put16(image, options.pe_offset + 6, options.section_count);
        put16(image, options.pe_offset + 20, options.optional_size);

        if (options.optional_size >= 2)
            put16(image, options.pe_offset + 24, options.optional_magic);

        if (options.optional_size >= optional_header_minimum) {
            const std::uint64_t optional = options.pe_offset + 24;

            put32(image, optional + optional_size_of_image, options.size_of_image);
            put32(image, optional + optional_size_of_headers, options.size_of_headers);
            put32(image, optional + optional_rva_count, options.rva_count);
        }

        std::uint64_t header_offset = table_offset;

        for (const section_spec& section : sections) {
            for (unsigned int index = 0; index < 8 && section.name[index] != '\0';
                 ++index) {
                image[header_offset + index] =
                    static_cast<std::uint8_t>(section.name[index]);
            }

            put32(image, header_offset + 8, section.virtual_size);
            put32(image, header_offset + 12, section.virtual_address);
            put32(image, header_offset + 16, section.raw_size);

            header_offset += section_header_size;
        }

        return image;
    }

    bool is_rejected(const bytes& image, std::size_t mapped_size) {
        astia::uki::pe_image parsed;

        return !astia::uki::validate_pe_image(image.data(), mapped_size, parsed);
    }

    bool is_rejected(const bytes& image) {
        return is_rejected(image, image.size());
    }

    struct legacy_section {
        const std::uint8_t* data = nullptr;
        std::uint64_t       size = 0;
    };

    // Pre-fix find_section() with no bounds checks, kept to prove the
    // malformed fixtures pass the old parser and fail the new validation.
    legacy_section legacy_find_section(const void* image, const char* name) {
        const auto* bytes = static_cast<const std::uint8_t*>(image);

        if (get16(bytes) != 0x5a4d)
            return {};

        const std::uint32_t pe_offset = get32(bytes + 0x3c);
        const auto*         pe        = bytes + pe_offset;

        if (get32(pe) != 0x00004550)
            return {};

        const std::uint16_t section_count = get16(pe + 6);
        const std::uint16_t optional_size = get16(pe + 20);
        const auto*         table         = pe + 24 + optional_size;

        for (std::uint16_t index = 0; index < section_count; ++index) {
            const auto* header =
                table + static_cast<std::uint32_t>(index) * section_header_size;

            bool matches = true;

            for (unsigned int letter = 0; letter < 8; ++letter) {
                if (header[letter] != static_cast<std::uint8_t>(name[letter])) {
                    matches = false;

                    break;
                }

                if (name[letter] == '\0')
                    break;
            }

            if (!matches)
                continue;

            const std::uint32_t virtual_size = get32(header + 8);
            const std::uint32_t address      = get32(header + 12);
            const std::uint32_t raw_size     = get32(header + 16);

            return {bytes + address, virtual_size != 0 ? virtual_size : raw_size};
        }

        return {};
    }
} // namespace

ASTIA_TEST(uki_pe_valid_image_loads_sections) {
    const auto image = build_image(
        {}, {{".astia", 0x100, 0x200, 0x100}, {".initrd", 0x80, 0x300, 0x80}});

    astia::uki::pe_image   parsed;
    astia::uki::pe_section kernel;
    astia::uki::pe_section initrd;

    ASTIA_CHECK(astia::uki::validate_pe_image(image.data(), image.size(), parsed));
    ASTIA_CHECK(astia::uki::find_pe_section(parsed, ".astia", kernel));
    ASTIA_CHECK(astia::uki::find_pe_section(parsed, ".initrd", initrd));
    ASTIA_CHECK(kernel.data == image.data() + 0x200);
    ASTIA_CHECK(kernel.size == 0x100);
    ASTIA_CHECK(initrd.data == image.data() + 0x300);
    ASTIA_CHECK(initrd.size == 0x80);
    ASTIA_CHECK(!astia::uki::find_pe_section(parsed, ".absent", kernel));
}

ASTIA_TEST(uki_pe_matches_eight_byte_section_name) {
    build_options options;

    options.section_count = 1;

    const auto image = build_image(options, {{".cmdline", 0x20, 0x200, 0x20}});

    astia::uki::pe_image   parsed;
    astia::uki::pe_section cmdline;

    ASTIA_CHECK(astia::uki::validate_pe_image(image.data(), image.size(), parsed));
    ASTIA_CHECK(astia::uki::find_pe_section(parsed, ".cmdline", cmdline));
    ASTIA_CHECK(cmdline.data == image.data() + 0x200);
    ASTIA_CHECK(cmdline.size == 0x20);
}

ASTIA_TEST(uki_pe_uses_virtual_size_for_payload) {
    build_options options;

    options.section_count = 1;

    const auto padded   = build_image(options, {{".astia", 0x19, 0x200, 0x200}});
    const auto raw_only = build_image(options, {{".astia", 0, 0x200, 0x40}});

    astia::uki::pe_image   parsed;
    astia::uki::pe_section kernel;

    ASTIA_CHECK(astia::uki::validate_pe_image(padded.data(), padded.size(), parsed));
    ASTIA_CHECK(astia::uki::find_pe_section(parsed, ".astia", kernel));
    ASTIA_CHECK(kernel.size == 0x19);

    ASTIA_CHECK(astia::uki::validate_pe_image(raw_only.data(), raw_only.size(), parsed));
    ASTIA_CHECK(astia::uki::find_pe_section(parsed, ".astia", kernel));
    ASTIA_CHECK(kernel.size == 0x40);
}

ASTIA_TEST(uki_pe_accepts_section_ending_at_image_end) {
    build_options options;

    options.mapped_size   = 0x400;
    options.size_of_image = 0x400;
    options.section_count = 1;

    const auto image = build_image(options, {{".astia", 0x200, 0x200, 0x200}});

    astia::uki::pe_image   parsed;
    astia::uki::pe_section kernel;

    ASTIA_CHECK(astia::uki::validate_pe_image(image.data(), image.size(), parsed));
    ASTIA_CHECK(astia::uki::find_pe_section(parsed, ".astia", kernel));
    ASTIA_CHECK(kernel.size == 0x200);
}

ASTIA_TEST(uki_pe_negative_control_unchecked_parser_accepts_malformed) {
    build_options options;

    options.mapped_size   = 0x400;
    options.size_of_image = 0x400;
    options.section_count = 1;

    const auto beyond = build_image(options, {{".astia", 0x40, 0x3f0, 0x40}});

    ASTIA_CHECK(is_rejected(beyond));

    const legacy_section legacy = legacy_find_section(beyond.data(), ".astia");

    ASTIA_CHECK(legacy.data == beyond.data() + 0x3f0);
    ASTIA_CHECK(legacy.size == 0x40);

    const auto zero = build_image(options, {{".astia", 0, 0x200, 0}});

    ASTIA_CHECK(is_rejected(zero));

    const legacy_section zero_legacy = legacy_find_section(zero.data(), ".astia");

    ASTIA_CHECK(zero_legacy.data == zero.data() + 0x200);
    ASTIA_CHECK(zero_legacy.size == 0);
}

ASTIA_TEST(uki_pe_rejects_section_beyond_image) {
    build_options options;

    options.mapped_size   = 0x400;
    options.size_of_image = 0x400;
    options.section_count = 1;

    ASTIA_CHECK(is_rejected(build_image(options, {{".astia", 0x40, 0x3f0, 0x40}})));
    ASTIA_CHECK(is_rejected(build_image(options, {{".astia", 0x20, 0xfffffff0, 0x20}})));
}

ASTIA_TEST(uki_pe_rejects_size_of_image_smaller_than_sections) {
    build_options options;

    options.mapped_size   = 0x1000;
    options.size_of_image = 0x500;
    options.section_count = 1;

    ASTIA_CHECK(is_rejected(build_image(options, {{".astia", 0x100, 0x480, 0x100}})));
}

ASTIA_TEST(uki_pe_rejects_section_table_beyond_image) {
    build_options options;

    options.mapped_size     = 0x200;
    options.size_of_image   = 0x200;
    options.size_of_headers = 0x200;
    options.pe_offset       = 0x80;
    options.section_count   = 4;

    ASTIA_CHECK(is_rejected(build_image(
        options, {{".astia", 0x40, 0x200, 0x40}, {".initrd", 0x40, 0x240, 0x40}})));
}

ASTIA_TEST(uki_pe_rejects_number_of_sections_overflow) {
    build_options options;

    options.section_count = 0xffff;

    ASTIA_CHECK(is_rejected(build_image(
        options, {{".astia", 0x40, 0x200, 0x40}, {".initrd", 0x40, 0x240, 0x40}})));
}

ASTIA_TEST(uki_pe_rejects_zero_size_section) {
    build_options options;

    options.section_count = 1;

    ASTIA_CHECK(is_rejected(build_image(options, {{".astia", 0, 0x200, 0}})));
}

ASTIA_TEST(uki_pe_rejects_truncated_images) {
    const auto image = build_image(
        {}, {{".astia", 0x100, 0x200, 0x100}, {".initrd", 0x80, 0x300, 0x80}});

    for (std::size_t size :
         {std::size_t{0}, std::size_t{1}, std::size_t{0x3c}, std::size_t{0x3f},
          std::size_t{0x40}, std::size_t{0x50}, std::size_t{0x57}}) {
        ASTIA_CHECK(is_rejected(image, size));
    }
}

ASTIA_TEST(uki_pe_rejects_truncated_optional_header) {
    build_options options;

    options.mapped_size   = 0x100;
    options.section_count = 1;

    const auto image = build_image(options, {{".astia", 0x40, 0x200, 0x40}});

    ASTIA_CHECK(is_rejected(image, 0x100));
}

ASTIA_TEST(uki_pe_rejects_pe_header_beyond_image) {
    build_options options;

    options.mapped_size   = 0x200;
    options.size_of_image = 0x200;
    options.pe_offset     = 0x1f0;
    options.section_count = 1;

    const auto image = build_image(options, {{".astia", 0x40, 0x200, 0x40}});

    ASTIA_CHECK(is_rejected(image, 0x200));
}

ASTIA_TEST(uki_pe_rejects_short_optional_header) {
    build_options options;

    options.optional_size = 64;
    options.section_count = 1;

    ASTIA_CHECK(is_rejected(build_image(options, {{".astia", 0x40, 0x200, 0x40}})));
}

ASTIA_TEST(uki_pe_rejects_optional_header_fields_beyond_optional_size) {
    build_options options;

    options.rva_count     = 100;
    options.section_count = 1;

    ASTIA_CHECK(is_rejected(build_image(options, {{".astia", 0x40, 0x200, 0x40}})));
}

ASTIA_TEST(uki_pe_rejects_malformed_headers) {
    const std::vector<section_spec> sections{{".astia", 0x40, 0x200, 0x40}};
    build_options                   options;

    options.dos_magic     = 0x1234;
    options.section_count = 1;

    ASTIA_CHECK(is_rejected(build_image(options, sections)));

    options               = {};
    options.section_count = 1;
    options.pe_signature  = 0x12345678;

    ASTIA_CHECK(is_rejected(build_image(options, sections)));

    options                = {};
    options.section_count  = 1;
    options.optional_magic = 0x010b;

    ASTIA_CHECK(is_rejected(build_image(options, sections)));

    options               = {};
    options.section_count = 0;

    ASTIA_CHECK(is_rejected(build_image(options, sections)));

    options               = {};
    options.section_count = 1;
    options.size_of_image = 0;

    ASTIA_CHECK(is_rejected(build_image(options, sections)));

    options               = {};
    options.section_count = 1;
    options.size_of_image = 0x2000;

    ASTIA_CHECK(is_rejected(build_image(options, sections)));

    options                 = {};
    options.section_count   = 1;
    options.size_of_headers = 0;

    ASTIA_CHECK(is_rejected(build_image(options, sections)));

    options                 = {};
    options.section_count   = 1;
    options.size_of_headers = 0x1001;

    ASTIA_CHECK(is_rejected(build_image(options, sections)));
}
