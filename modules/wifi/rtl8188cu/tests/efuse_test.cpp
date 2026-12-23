#include "efuse.hpp"
#include "fake_register_io.hpp"
#include "registers.hpp"
#include <initializer_list>

#include <cstdio>

namespace {
    using astia::u8;
    using astia::usz;
    using astia::rtl8188cu::efuse_info;
    using astia::rtl8188cu::efuse_map_bytes;
    using astia::rtl8188cu::read_efuse_info;
    using astia::rtl8188cu::valid_mac;
    using astia::rtl8188cu::test::fake_delay;
    using astia::rtl8188cu::test::fake_register_io;

    int failures = 0;

    void check(bool condition, const char* text) {
        if (condition)
            return;

        std::printf("FAIL %s\n", text);
        ++failures;
    }

    /// Builds a physical EFUSE image: PG header byte followed by the enabled
    /// words' data bytes.
    struct efuse_builder {
        u8  data[512]{};
        usz length = 0;

        void add(u8 header, std::initializer_list<u8> bytes) {
            data[length++] = header;

            for (u8 byte : bytes) {
                data[length++] = byte;
            }
        }

        void terminate() {
            data[length++] = 0xff;
        }
    };
} // namespace

int main() {
    // A module efuse: id, channel plan, firmware version/customer id and the
    // MAC address spread over sections 12 and 13.
    const u8 mac[6] = {0x00, 0x0a, 0xeb, 0x12, 0x34, 0x56};

    efuse_builder image;

    image.add(0x0e, {0x29, 0x81}); // section 0 word 0: EEPROM id
    image.add(0x5e, {0x33, 0x44}); // section 5 word 0: channel plan
    // Section 6 word 0 through an extended header: 0x0f in the low five
    // bits, the section high bits in 7:5, then the word-enable byte.
    image.add(0xcf, {0x0e, 0x11, 0x55});
    // MAC 0x67 starts at the high byte of section 12 word 3, then continues
    // through section 13 words 0-2.
    image.add(0xc7, {0x00, mac[0]});
    image.add(0xd8, {mac[1], mac[2], mac[3], mac[4], mac[5], 0x00});
    image.terminate();

    {
        fake_register_io io;
        fake_delay       wait;

        io.efuse_content                           = image.data;
        io.efuse_length                            = image.length;
        io.registers[astia::rtl8188cu::reg_9346cr] = 0x20; // autoload done

        efuse_info info;

        check(read_efuse_info(io, wait, info), "efuse read succeeds");
        check(!info.autoload_failed, "autoload ok");
        check(info.version == 0x5511, "version decoded");
        check(info.customer_id == 0x55, "customer id decoded");
        check(info.channel_plan == 0x33, "channel plan decoded");

        bool same = true;

        for (usz index = 0; index < 6; ++index) {
            if (info.mac[index] != mac[index])
                same = false;
        }

        check(same, "mac decoded");
        check(valid_mac(info.mac), "mac valid");
        check(wait.total_us > 0, "efuse byte reads paused");
    }

    // A failed autoload leaves the map all ones.
    {
        fake_register_io io;
        fake_delay       wait;

        io.efuse_content                           = image.data;
        io.efuse_length                            = image.length;
        io.registers[astia::rtl8188cu::reg_9346cr] = 0; // autoload failed

        efuse_info info;

        check(read_efuse_info(io, wait, info), "failed autoload read succeeds");
        check(info.autoload_failed, "autoload failure reported");
        check(!valid_mac(info.mac), "failed mac invalid");
    }

    // A map without the EEPROM id is treated as failed.
    {
        efuse_builder blank;

        blank.terminate();

        fake_register_io io;
        fake_delay       wait;

        io.efuse_content                           = blank.data;
        io.efuse_length                            = blank.length;
        io.registers[astia::rtl8188cu::reg_9346cr] = 0x20;

        efuse_info info;

        check(read_efuse_info(io, wait, info), "blank map read succeeds");
        check(info.autoload_failed, "blank map rejected");
    }

    // The map reader refuses a request bigger than the logical map.
    {
        fake_register_io io;
        fake_delay       wait;

        u8 map[efuse_map_bytes + 1]{};

        check(!astia::rtl8188cu::read_efuse_map(io, wait, map, sizeof map),
              "oversized map refused");
    }

    // MAC validity rules.
    {
        const u8 zero[6]  = {};
        const u8 ones[6]  = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
        const u8 group[6] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06};

        check(!valid_mac(zero), "zero mac invalid");
        check(!valid_mac(ones), "ones mac invalid");
        check(!valid_mac(group), "multicast mac invalid");
    }

    if (failures != 0) {
        std::printf("%d efuse test(s) failed\n", failures);

        return 1;
    }

    std::printf("PASS efuse_unit\n");

    return 0;
}
