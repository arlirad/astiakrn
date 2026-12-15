#include "eapol.hpp"

#include "wpa2.hpp"

namespace astia::wifi {
    namespace {
        u16 read_be16(const u8* data) {
            return static_cast<u16>(static_cast<u16>(data[0]) << 8 |
                                    static_cast<u16>(data[1]));
        }

        void write_be16(u8* data, u16 value) {
            data[0] = static_cast<u8>(value >> 8);
            data[1] = static_cast<u8>(value);
        }

        constexpr usz descriptor_offset  = 4;
        constexpr usz key_info_offset    = 5;
        constexpr usz key_length_offset  = 7;
        constexpr usz replay_offset      = 9;
        constexpr usz nonce_offset       = 17;
        constexpr usz data_length_offset = 97;
        constexpr u8  eapol_version      = 2;
    } // namespace

    bool parse_eapol_key(span<const u8> frame, eapol_key& out) {
        if (frame.size() < eapol_data_offset)
            return false;

        if (frame[1] != eapol_type_key || frame[descriptor_offset] != key_descriptor_rsn)
            return false;

        const usz body = read_be16(frame.data() + 2);

        if (body + eapol_header_bytes > frame.size())
            return false;

        out.key_info   = read_be16(frame.data() + key_info_offset);
        out.key_length = read_be16(frame.data() + key_length_offset);

        for (usz index = 0; index < 8; ++index) {
            out.replay[index] = frame[replay_offset + index];
        }

        for (usz index = 0; index < eapol_nonce_bytes; ++index) {
            out.nonce[index] = frame[nonce_offset + index];
        }

        const usz data_length = read_be16(frame.data() + data_length_offset);

        if (eapol_data_offset + data_length > frame.size())
            return false;

        out.data = span<const u8>(frame.data() + eapol_data_offset, data_length);

        return true;
    }

    usz build_eapol_key(const eapol_key& key, span<const u8> data, u8* out,
                        usz capacity) {
        const usz total = eapol_data_offset + data.size();

        if (out == nullptr || capacity < total)
            return 0;

        out[0] = eapol_version;
        out[1] = eapol_type_key;

        write_be16(out + 2, static_cast<u16>(total - eapol_header_bytes));

        out[descriptor_offset] = key_descriptor_rsn;

        write_be16(out + key_info_offset, key.key_info);
        write_be16(out + key_length_offset, key.key_length);

        for (usz index = 0; index < 8; ++index) {
            out[replay_offset + index] = key.replay[index];
        }

        for (usz index = 0; index < eapol_nonce_bytes; ++index) {
            out[nonce_offset + index] = key.nonce[index];
        }

        for (usz index = nonce_offset + eapol_nonce_bytes; index < eapol_data_offset;
             ++index) {
            out[index] = 0;
        }

        write_be16(out + data_length_offset, static_cast<u16>(data.size()));

        for (usz index = 0; index < data.size(); ++index) {
            out[eapol_data_offset + index] = data[index];
        }

        return total;
    }

    void eapol_mic(const u8 kck[eapol_mic_bytes], u8* frame, usz length) {
        if (frame == nullptr || length < eapol_mic_offset + eapol_mic_bytes)
            return;

        for (usz index = 0; index < eapol_mic_bytes; ++index) {
            frame[eapol_mic_offset + index] = 0;
        }

        u8 digest[sha1_bytes];

        hmac_sha1(span<const u8>(kck, eapol_mic_bytes), span<const u8>(frame, length),
                  digest);

        for (usz index = 0; index < eapol_mic_bytes; ++index) {
            frame[eapol_mic_offset + index] = digest[index];
        }
    }
} // namespace astia::wifi
