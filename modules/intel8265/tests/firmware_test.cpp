#include "firmware.hpp"

#include <cstdio>

namespace {
    using astia::span;
    using astia::u32;
    using astia::u8;
    using astia::usz;
    using astia::intel8265::firmware;
    using astia::intel8265::firmware_error;
    using astia::intel8265::firmware_image;
    using astia::intel8265::parse_firmware;

    int failures = 0;

    void check(bool condition, const char* text) {
        if (condition)
            return;

        std::printf("FAIL %s\n", text);
        ++failures;
    }

    class builder {
        public:
        u8  data[4096]{};
        usz length = 0;

        void put_u32(u32 value) {
            data[length++] = static_cast<u8>(value);
            data[length++] = static_cast<u8>(value >> 8);
            data[length++] = static_cast<u8>(value >> 16);
            data[length++] = static_cast<u8>(value >> 24);
        }

        void put_bytes(const u8* source, usz count) {
            for (usz index = 0; index < count; ++index) {
                data[length++] = source[index];
            }
        }

        void header(u32 version, u32 build) {
            length = 88;

            const u8 magic[] = {0x49, 0x57, 0x4c, 0x0a};

            for (usz index = 0; index < sizeof magic; ++index) {
                data[4 + index] = magic[index];
            }

            write_u32(72, version);
            write_u32(76, build);
        }

        void tlv(u32 type, const u8* body, usz count) {
            put_u32(type);
            put_u32(static_cast<u32>(count));
            put_bytes(body, count);

            while (length % 4 != 0) {
                data[length++] = 0;
            }
        }

        void section(u32 type, u32 offset, const u8* body, usz count) {
            u8  buffer[64];
            usz at = 0;

            buffer[at++] = static_cast<u8>(offset);
            buffer[at++] = static_cast<u8>(offset >> 8);
            buffer[at++] = static_cast<u8>(offset >> 16);
            buffer[at++] = static_cast<u8>(offset >> 24);

            for (usz index = 0; index < count; ++index) {
                buffer[at++] = body[index];
            }

            tlv(type, buffer, at);
        }

        span<const u8> view() const {
            return span<const u8>(data, length);
        }

        private:
        void write_u32(usz offset, u32 value) {
            data[offset]     = static_cast<u8>(value);
            data[offset + 1] = static_cast<u8>(value >> 8);
            data[offset + 2] = static_cast<u8>(value >> 16);
            data[offset + 3] = static_cast<u8>(value >> 24);
        }
    };

    void test_valid() {
        builder image;

        image.header(0x24, 0xc8e8e144);

        const u8 paging[] = {0x00, 0x70, 0x02, 0x00};

        image.tlv(32, paging, sizeof paging);

        const u8 init_payload[] = {1, 2, 3, 4};

        image.section(20, 0x404000, init_payload, sizeof init_payload);

        const u8 rt_payload[] = {5, 6};

        image.section(19, 0x8000, rt_payload, sizeof rt_payload);

        const u8 unknown[] = {7};

        image.tlv(999, unknown, sizeof unknown);

        firmware             parsed;
        const firmware_error error = parse_firmware(image.view(), parsed);

        check(error == firmware_error::none, "valid image parses");
        check(parsed.version == 0x24, "version comes from the header");
        check(parsed.build == 0xc8e8e144, "build comes from the header");
        check(parsed.paging_size == 0x27000, "paging TLV is decoded");
        check(parsed.init.count == 1, "one init section");
        check(parsed.runtime.count == 1, "one runtime section");
        check(parsed.init.sections[0].offset == 0x404000, "init offset");
        check(parsed.init.sections[0].data.size() == sizeof init_payload,
              "init data length");
        check(parsed.init.sections[0].data[3] == 4, "init data content");
        check(parsed.runtime.sections[0].offset == 0x8000, "runtime offset");
        check(parsed.runtime.sections[0].data.size() == sizeof rt_payload,
              "runtime data length");
        check(parsed.runtime.sections[0].data[0] == 5, "runtime data content");
    }

    void test_short() {
        builder  image;
        firmware parsed;

        image.header(0x24, 0);
        check(parse_firmware(span<const u8>(image.data, 10), parsed) ==
                  firmware_error::too_short,
              "short header is rejected");
    }

    void test_bad_magic() {
        builder  image;
        firmware parsed;

        image.header(0x24, 0);

        image.data[4] = 0;

        check(parse_firmware(image.view(), parsed) == firmware_error::bad_magic,
              "bad magic is rejected");
    }

    void test_truncated() {
        builder  image;
        firmware parsed;

        image.header(0x24, 0);
        image.put_u32(32);

        check(parse_firmware(image.view(), parsed) == firmware_error::truncated_tlv,
              "TLV header cut short is rejected");

        builder oversized;

        oversized.header(0x24, 0);
        oversized.put_u32(32);
        oversized.put_u32(16);

        check(parse_firmware(oversized.view(), parsed) == firmware_error::truncated_tlv,
              "TLV body past the end is rejected");

        builder unpadded;

        unpadded.header(0x24, 0);
        unpadded.put_u32(999);
        unpadded.put_u32(3);

        for (usz index = 0; index < 3; ++index) {
            unpadded.data[unpadded.length++] = 1;
        }

        check(parse_firmware(unpadded.view(), parsed) == firmware_error::truncated_tlv,
              "missing TLV padding is rejected");
    }

    void test_invalid_lengths() {
        builder  image;
        firmware parsed;

        image.header(0x24, 0);

        const u8 short_body[] = {1, 2, 3};

        image.tlv(19, short_body, sizeof short_body);

        check(parse_firmware(image.view(), parsed) == firmware_error::invalid_tlv_length,
              "short section TLV is rejected");

        builder paging;

        paging.header(0x24, 0);
        paging.tlv(32, short_body, sizeof short_body);

        check(parse_firmware(paging.view(), parsed) == firmware_error::invalid_tlv_length,
              "short paging TLV is rejected");
    }

    void test_section_overflow() {
        builder  image;
        firmware parsed;

        image.header(0x24, 0);

        const u8 payload[] = {0};

        for (usz index = 0; index < firmware_image::section_max + 1; ++index) {
            image.section(19, static_cast<u32>(index), payload, sizeof payload);
        }

        check(parse_firmware(image.view(), parsed) == firmware_error::section_overflow,
              "too many sections are rejected");
    }

    void test_padding_skipped() {
        builder  image;
        firmware parsed;

        image.header(0x24, 0);

        const u8 odd[] = {1, 2, 3};

        image.tlv(999, odd, sizeof odd);

        const u8 paging[] = {0x00, 0x10, 0x00, 0x00};

        image.tlv(32, paging, sizeof paging);

        check(parse_firmware(image.view(), parsed) == firmware_error::none,
              "padded image parses");
        check(parsed.paging_size == 0x1000, "TLV after padding is decoded");
    }
} // namespace

int main() {
    test_valid();
    test_short();
    test_bad_magic();
    test_truncated();
    test_invalid_lengths();
    test_section_overflow();
    test_padding_skipped();

    if (failures != 0) {
        std::printf("%d failure(s)\n", failures);

        return 1;
    }

    std::printf("firmware: all checks passed\n");

    return 0;
}
