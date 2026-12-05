#include "acpi/hpet.hpp"
#include "test.hpp"

namespace {
    using astia::span;
    using astia::u16;
    using astia::u32;
    using astia::u64;
    using astia::u8;
    using astia::acpi::hpet_info;
    using astia::acpi::detail::table;

    void put_u16(u8* out, u16 value) {
        out[0] = static_cast<u8>(value);
        out[1] = static_cast<u8>(value >> 8);
    }

    void put_u32(u8* out, u32 value) {
        for (u32 i = 0; i < 4; ++i) {
            out[i] = static_cast<u8>(value >> (i * 8));
        }
    }

    void put_u64(u8* out, u64 value) {
        for (u32 i = 0; i < 8; ++i) {
            out[i] = static_cast<u8>(value >> (i * 8));
        }
    }

    void build_table(u8* out, u8 address_space, u64 base) {
        out[0] = 'H';
        out[1] = 'P';
        out[2] = 'E';
        out[3] = 'T';

        put_u32(out + 4, 56);

        out[8] = 1;

        put_u32(out + 36, 0x8086A201);

        out[40] = address_space;
        out[41] = 64;
        out[42] = 0;
        out[43] = 0;

        put_u64(out + 44, base);

        out[52] = 0;

        put_u16(out + 53, 14318);

        out[55] = 0;
    }

    table view(u8* bytes) {
        return table{span<const u8>(bytes, 56), 0};
    }
} // namespace

ASTIA_TEST(acpi_hpet_parses_the_table) {
    u8 bytes[56]{};

    hpet_info info{};

    build_table(bytes, 0, 0xFED00000);

    ASTIA_CHECK(astia::acpi::detail::parse_hpet(view(bytes), info));
    ASTIA_CHECK(info.valid);
    ASTIA_CHECK(info.base == 0xFED00000);
    ASTIA_CHECK(info.minimum_tick == 14318);
    ASTIA_CHECK(info.event_timer_block_id == 0x8086A201);
    ASTIA_CHECK(info.revision == 1);
}

ASTIA_TEST(acpi_hpet_rejects_bad_tables) {
    u8 bytes[56]{};

    hpet_info info{};
    table     short_table{span<const u8>(bytes, 55), 0};

    ASTIA_CHECK(!astia::acpi::detail::parse_hpet(short_table, info));
    ASTIA_CHECK(!info.valid);

    build_table(bytes, 1, 0xFED00000);
    ASTIA_CHECK(!astia::acpi::detail::parse_hpet(view(bytes), info));

    build_table(bytes, 0, 0);
    ASTIA_CHECK(!astia::acpi::detail::parse_hpet(view(bytes), info));
    ASTIA_CHECK(!info.valid);
}
