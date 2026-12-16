#include "alive.hpp"

namespace astia::intel8265 {
    namespace {
        u16 read_le16(const u8* data) {
            return static_cast<u16>(data[0]) | (static_cast<u16>(data[1]) << 8);
        }

        u32 read_le32(const u8* data) {
            return static_cast<u32>(data[0]) | (static_cast<u32>(data[1]) << 8) |
                   (static_cast<u32>(data[2]) << 16) | (static_cast<u32>(data[3]) << 24);
        }

        constexpr usz status_offset      = 0;
        constexpr usz lmac_major_offset  = 4;
        constexpr usz lmac_minor_offset  = 8;
        constexpr usz error_table_offset = 20;
        constexpr usz log_table_offset   = 24;
        constexpr usz scd_base_offset    = 40;
        constexpr usz payload_min        = 52;
    } // namespace

    bool parse_alive(span<const u8> payload, alive_data& out) {
        if (payload.size() < payload_min)
            return false;

        out.status            = read_le16(payload.data() + status_offset);
        out.lmac_major        = read_le32(payload.data() + lmac_major_offset);
        out.lmac_minor        = read_le32(payload.data() + lmac_minor_offset);
        out.error_event_table = read_le32(payload.data() + error_table_offset);
        out.log_event_table   = read_le32(payload.data() + log_table_offset);
        out.scd_base          = read_le32(payload.data() + scd_base_offset);

        return true;
    }
} // namespace astia::intel8265
