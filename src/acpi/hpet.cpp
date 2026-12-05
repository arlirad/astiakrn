#include "hpet.hpp"

namespace astia::acpi::detail {
    namespace {
        constexpr usz hpet_table_size = 56;

        u16 read_u16(const u8* bytes) {
            return static_cast<u16>(static_cast<u16>(bytes[0]) |
                                    (static_cast<u16>(bytes[1]) << 8));
        }

        u32 read_u32(const u8* bytes) {
            return static_cast<u32>(bytes[0]) | (static_cast<u32>(bytes[1]) << 8) |
                   (static_cast<u32>(bytes[2]) << 16) |
                   (static_cast<u32>(bytes[3]) << 24);
        }

        u64 read_u64(const u8* bytes) {
            u64 value = 0;

            for (usz i = 0; i < 8; ++i) {
                value |= static_cast<u64>(bytes[i]) << (i * 8);
            }

            return value;
        }
    } // namespace

    bool parse_hpet(const table& source, hpet_info& out) {
        out = {};

        if (source.bytes.size() < hpet_table_size)
            return false;

        const u8* bytes = source.bytes.data();

        // 36-byte SDT header followed by the event timer block id and a
        // 12-byte GAS.  Only system-memory HPET windows are usable here.
        const u8 address_space = bytes[40];

        if (address_space != 0)
            return false;

        const u64 base = read_u64(bytes + 44);
        if (base == 0)
            return false;

        out.base                 = base;
        out.event_timer_block_id = read_u32(bytes + 36);
        out.minimum_tick         = read_u16(bytes + 53);
        out.revision             = bytes[8];
        out.page_protection      = bytes[55];
        out.valid                = true;

        return true;
    }
} // namespace astia::acpi::detail
