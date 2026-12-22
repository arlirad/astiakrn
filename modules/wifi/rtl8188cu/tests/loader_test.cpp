#include "fake_register_io.hpp"
#include "firmware.hpp"
#include "loader.hpp"

#include <cstdio>

namespace {
    using astia::span;
    using astia::u8;
    using astia::rtl8188cu::firmware_image;
    using astia::rtl8188cu::firmware_loader;
    using astia::rtl8188cu::loader_error;
    using astia::rtl8188cu::parse_firmware;
    using astia::rtl8188cu::test::fake_delay;
    using astia::rtl8188cu::test::fake_register_io;

    int failures = 0;

    void check(bool condition, const char* text) {
        if (condition)
            return;

        std::printf("FAIL %s\n", text);
        ++failures;
    }

    /// Build a payload large enough for two MCU pages with a recognizable
    /// pattern, and parse it into an image.
    bool make_image(u8* raw, astia::usz length, firmware_image& image) {
        for (astia::usz index = 0; index < length; ++index) {
            raw[index] = static_cast<u8>(index * 7 + 3);
        }

        // No header: the whole buffer is payload.
        raw[0] = 0;

        astia::rtl8188cu::firmware_error error = astia::rtl8188cu::firmware_error::none;

        return parse_firmware(span<const u8>(raw, length), image, error);
    }
} // namespace

int main() {
    // A two-page download writes both pages with the right page selects and
    // reaches the ready handshake.
    {
        static u8 raw[5000];

        firmware_image image;

        check(make_image(raw, sizeof raw, image), "image built");

        fake_register_io io;
        fake_delay       wait;
        firmware_loader  loader(io, wait);

        loader_error error = loader_error::none;

        check(loader.download(image, error), "download ok");
        check(error == loader_error::none, "download no error");
        check(io.firmware_bytes == sizeof raw, "all bytes written");

        bool same = true;

        for (astia::usz index = 0; index < sizeof raw; ++index) {
            if (io.firmware[index] != raw[index]) {
                same = false;

                break;
            }
        }

        check(same, "firmware bytes match");

        // Two pages, so the page register holds the last page written.
        check(io.last_page() == 1, "last page select");
    }

    // A checksum report that never arrives is a checksum timeout, not a
    // ready timeout.
    {
        static u8 raw[3000];

        firmware_image image;

        check(make_image(raw, sizeof raw, image), "checksum image built");

        fake_register_io io;

        io.report_checksum = false;

        fake_delay      wait;
        firmware_loader loader(io, wait);
        loader_error    error = loader_error::none;

        check(!loader.download(image, error), "checksum download fails");
        check(error == loader_error::checksum_timeout, "checksum timeout error");
    }

    // A ready interrupt that never fires exhausts the bounded poll and
    // delays between attempts.
    {
        static u8 raw[3000];

        firmware_image image;

        check(make_image(raw, sizeof raw, image), "ready image built");

        fake_register_io io;

        io.report_ready = false;

        fake_delay      wait;
        firmware_loader loader(io, wait);
        loader_error    error = loader_error::none;

        check(!loader.download(image, error), "ready download fails");
        check(error == loader_error::ready_timeout, "ready timeout error");
        check(wait.calls == astia::rtl8188cu::fw_polling_timeout, "bounded ready polls");
    }

    // An empty image is refused before touching the hardware.
    {
        fake_register_io io;
        fake_delay       wait;
        firmware_loader  loader(io, wait);
        loader_error     error = loader_error::none;

        check(!loader.download(firmware_image{}, error), "empty image refused");
        check(io.writes == 0, "no writes for empty image");
    }

    if (failures != 0) {
        std::printf("%d loader test(s) failed\n", failures);

        return 1;
    }

    std::printf("PASS loader_unit\n");

    return 0;
}
