#include "idprom.hpp"
#include "test.hpp"

namespace {
    using namespace astia;
    namespace idprom = astia::plat::sparc_sun4m::idprom;

    /// Build a Sun IDPROM image the way QEMU's sun_nvram.c does: type, machine
    /// id, MAC, date, hostid (the MAC's last three bytes) and the XOR
    /// checksum.
    void make_image(u8 (&raw)[idprom::length], u8 type, const u8 (&mac)[6]) {
        for (u32 index = 0; index < idprom::length; ++index) {
            raw[index] = 0;
        }

        raw[0] = type;
        raw[1] = 0x80; // SS-5

        for (u32 index = 0; index < 6; ++index) {
            raw[2 + index] = mac[index];
        }

        raw[8]  = 0x20; // date of manufacture
        raw[9]  = 0x21;
        raw[10] = 0x01;
        raw[11] = 0x01;
        raw[12] = mac[3]; // hostid
        raw[13] = mac[4];
        raw[14] = mac[5];
        raw[15] = idprom::checksum(raw);
    }
} // namespace

ASTIA_TEST(idprom_valid_header_yields_the_mac) {
    u8 raw[idprom::length];
    u8 mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
    u8 parsed[6]{};

    make_image(raw, idprom::type_sun, mac);

    ASTIA_CHECK(idprom::parse_mac(raw, parsed));

    for (u32 index = 0; index < 6; ++index) {
        ASTIA_CHECK(parsed[index] == mac[index]);
    }
}

ASTIA_TEST(idprom_bad_checksum_is_rejected) {
    u8 raw[idprom::length];
    u8 mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
    u8 parsed[6]{};

    make_image(raw, idprom::type_sun, mac);

    raw[15] ^= 0x01;

    ASTIA_CHECK(!idprom::parse_mac(raw, parsed));
}

ASTIA_TEST(idprom_non_sun_header_is_rejected) {
    u8 raw[idprom::length];
    u8 mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
    u8 parsed[6]{};

    // An empty/unwritten NVRAM area has type 0.
    make_image(raw, 0, mac);

    ASTIA_CHECK(!idprom::parse_mac(raw, parsed));
}

ASTIA_TEST(idprom_multicast_address_is_rejected) {
    u8 raw[idprom::length];
    u8 mac[6] = {0x01, 0x00, 0x5e, 0x00, 0x00, 0x01};
    u8 parsed[6]{};

    make_image(raw, idprom::type_sun, mac);

    ASTIA_CHECK(!idprom::parse_mac(raw, parsed));
}

ASTIA_TEST(idprom_empty_and_broadcast_addresses_are_rejected) {
    u8 raw[idprom::length];
    u8 parsed[6]{};
    u8 zero[6]{};
    u8 ones[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

    make_image(raw, idprom::type_sun, zero);
    ASTIA_CHECK(!idprom::parse_mac(raw, parsed));

    make_image(raw, idprom::type_sun, ones);
    ASTIA_CHECK(!idprom::parse_mac(raw, parsed));
}
