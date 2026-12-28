#include "usb_data.hpp"

namespace astia::rtl8188cu {
    namespace {
        void put_le32(u8* at, u32 value) {
            at[0] = static_cast<u8>(value);
            at[1] = static_cast<u8>(value >> 8);
            at[2] = static_cast<u8>(value >> 16);
            at[3] = static_cast<u8>(value >> 24);
        }

        u32 get_le32(const u8* at) {
            return static_cast<u32>(at[0]) | (static_cast<u32>(at[1]) << 8) |
                   (static_cast<u32>(at[2]) << 16) | (static_cast<u32>(at[3]) << 24);
        }

        u16 get_le16(const u8* at) {
            return static_cast<u16>(static_cast<u16>(at[0]) |
                                    static_cast<u16>(static_cast<u16>(at[1]) << 8));
        }

        // Descriptor dword offsets (struct tx_desc_92c / rx_desc_92c).
        constexpr usz tx_dword_0 = 0;
        constexpr usz tx_dword_1 = 4;
        constexpr usz tx_dword_4 = 16;
        constexpr usz tx_dword_5 = 20;
        constexpr usz tx_dword_7 = 28;

        constexpr usz rx_dword_0 = 0;
        constexpr usz rx_dword_3 = 12;
    } // namespace

    void build_tx_descriptor(u8* out, usz payload_length, const tx_options& options) {
        if (out == nullptr)
            return;

        for (usz index = 0; index < tx_descriptor_bytes; ++index) {
            out[index] = 0;
        }

        // Dword 0: packet size, header offset, segment flags and ownership.
        u32 dword0 = static_cast<u32>(payload_length & 0xffffu);

        dword0 |= static_cast<u32>(tx_descriptor_bytes & 0xffu) << 16;

        if (options.broadcast)
            dword0 |= 1u << 24;

        dword0 |= 1u << 26; // last segment
        dword0 |= 1u << 27; // first segment
        dword0 |= 1u << 31; // own

        // Dword 1: MAC id, queue selector and rate table index.
        const u32 dword1 = (options.mac_id & 0x1fu) |
                           ((static_cast<u32>(options.queue) & 0x1fu) << 8) |
                           ((options.rate_id & 0x0fu) << 16);

        // Dword 4: driver rate selection and disabled fallback.
        u32 dword4 = 0;

        if (options.use_rate)
            dword4 |= 1u << 8;

        // Dword 5: fixed rate plus the vendor's fallback limits.
        const u32 dword5 = (options.rate & 0x3fu) | (0x1fu << 8) | (0x0fu << 13);

        put_le32(out + tx_dword_0, dword0);
        put_le32(out + tx_dword_1, dword1);
        put_le32(out + tx_dword_4, dword4);
        put_le32(out + tx_dword_5, dword5);

        const u16 checksum = tx_descriptor_checksum(out);

        put_le32(out + tx_dword_7, (get_le32(out + tx_dword_7) & 0xffff0000u) | checksum);
    }

    u16 tx_descriptor_checksum(const u8* descriptor) {
        if (descriptor == nullptr)
            return 0;

        u16 checksum = 0;

        // Sixteen 16-bit words cover the 32-byte descriptor; the checksum
        // field itself is cleared before computing.
        for (usz word = 0; word < 16; ++word) {
            u16 value = get_le16(descriptor + word * 2);

            if (word == 14)
                value = 0;

            checksum ^= value;
        }

        return checksum;
    }

    bool parse_rx_descriptor(span<const u8> descriptor, rx_descriptor& out) {
        out = {};

        if (descriptor.size() < rx_descriptor_bytes)
            return false;

        const u8* data = descriptor.data();

        const u32 dword0 = get_le32(data + rx_dword_0);

        out.length            = static_cast<u16>(dword0 & 0x3fffu);
        out.crc_error         = (dword0 & (1u << 14)) != 0;
        out.icv_error         = (dword0 & (1u << 15)) != 0;
        out.driver_info_bytes = ((dword0 >> 16) & 0x0fu) * rx_driver_info_unit;
        out.shift             = static_cast<u8>((dword0 >> 24) & 0x03u);
        out.phy_status        = (dword0 & (1u << 26)) != 0;
        // The descriptor bit means "decrypted in software"; the driver
        // reports the complement (rtlwifi: decrypted = !swdec).
        out.decrypted = (dword0 & (1u << 27)) == 0;

        const u32 dword3 = get_le32(data + rx_dword_3);

        out.rate = static_cast<u8>(dword3 & 0x3fu);
        out.ht   = (dword3 & (1u << 6)) != 0;

        return true;
    }

    span<const u8> rx_payload(span<const u8> buffer, const rx_descriptor& info) {
        const usz start = rx_descriptor_bytes + info.driver_info_bytes + info.shift;

        if (start >= buffer.size())
            return {};

        const usz available = buffer.size() - start;
        const usz length    = info.length < available ? info.length : available;

        return span<const u8>(buffer.data() + start, length);
    }
} // namespace astia::rtl8188cu
