#include "firmware.hpp"

#include <cstdio>

namespace {
    using astia::span;
    using astia::u16;
    using astia::u8;
    using astia::usz;
    using astia::rtl8188cu::firmware_error;
    using astia::rtl8188cu::firmware_image;
    using astia::rtl8188cu::firmware_page;
    using astia::rtl8188cu::firmware_page_count;
    using astia::rtl8188cu::parse_firmware;

    int failures = 0;

    void check(bool condition, const char* text) {
        if (condition)
            return;

        std::printf("FAIL %s\n", text);
        ++failures;
    }

    void put_u16(u8* data, usz at, u16 value) {
        data[at]     = static_cast<u8>(value);
        data[at + 1] = static_cast<u8>(value >> 8);
    }
} // namespace

int main() {
    // Raw image without the rtlwifi header: everything is payload.
    {
        u8 raw[300]{};

        for (usz index = 0; index < sizeof raw; ++index) {
            raw[index] = static_cast<u8>(index);
        }

        firmware_image image;
        firmware_error error = firmware_error::none;

        check(parse_firmware(span<const u8>(raw, sizeof raw), image, error),
              "raw accepted");
        check(error == firmware_error::none, "raw no error");
        check(!image.has_header, "raw has no header");
        check(image.size() == sizeof raw, "raw size kept");
        check(firmware_page_count(image) == 1, "raw one page");
    }

    // Header with the 8188/8192 signature is stripped.
    {
        u8 raw[32 + 5000]{};

        put_u16(raw, 0, 0x88c0);
        put_u16(raw, 4, 0x1234);

        raw[6] = 7;

        put_u16(raw, 12, 5000);

        firmware_image image;
        firmware_error error = firmware_error::none;

        check(parse_firmware(span<const u8>(raw, sizeof raw), image, error),
              "header accepted");
        check(image.has_header, "header detected");
        check(image.header.version == 0x1234, "header version");
        check(image.header.subversion == 7, "header subversion");
        check(image.header.ramcode_size == 5000, "header ramcode size");
        check(image.size() == 5000, "header stripped");
        check(firmware_page_count(image) == 2, "two pages");

        const span<const u8> first = firmware_page(image, 0);

        check(first.size() == 4096, "first page full");
        check(first.data() == raw + 32, "first page starts after header");

        const span<const u8> second = firmware_page(image, 1);

        check(second.size() == 5000 - 4096, "second page short");
        check(firmware_page(image, 2).empty(), "no third page");
    }

    // The 92C signature is accepted too.
    {
        u8 raw[64]{};

        put_u16(raw, 0, 0x92c0);

        firmware_image image;
        firmware_error error = firmware_error::none;

        check(parse_firmware(span<const u8>(raw, sizeof raw), image, error),
              "92c accepted");
        check(image.has_header, "92c header");
    }

    // A near-miss signature is payload, not a header.
    {
        u8 raw[64]{};

        put_u16(raw, 0, 0x92d0);

        firmware_image image;
        firmware_error error = firmware_error::none;

        check(parse_firmware(span<const u8>(raw, sizeof raw), image, error),
              "near miss accepted");
        check(!image.has_header, "near miss no header");
    }

    // An empty file has nothing to download.
    {
        firmware_image image;
        firmware_error error = firmware_error::none;

        check(!parse_firmware(span<const u8>(), image, error), "empty rejected");
        check(error == firmware_error::empty, "empty error");
    }

    // Oversized images cannot fit the four MCU pages.
    {
        static u8 raw[0x3000 + 1]{};

        firmware_image image;
        firmware_error error = firmware_error::none;

        check(!parse_firmware(span<const u8>(raw, sizeof raw), image, error),
              "oversize rejected");
        check(error == firmware_error::too_large, "oversize error");
    }

    if (failures != 0) {
        std::printf("%d firmware test(s) failed\n", failures);

        return 1;
    }

    std::printf("PASS firmware_unit\n");

    return 0;
}
