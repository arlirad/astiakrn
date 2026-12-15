#include "handshake.hpp"

#include "aes.hpp"
#include "eapol.hpp"
#include "wpa2.hpp"

namespace astia::wifi {
    namespace {
        bool same_bytes(const u8* left, const u8* right, usz count) {
            for (usz index = 0; index < count; ++index) {
                if (left[index] != right[index])
                    return false;
            }

            return true;
        }

        void copy_bytes(u8* destination, const u8* source, usz count) {
            for (usz index = 0; index < count; ++index)
                destination[index] = source[index];
        }
    } // namespace

    void handshake::begin(const u8 pmk[32], span<const u8> sta,
                          span<const u8> bssid,
                          const u8 snonce[snonce_bytes]) {
        copy_bytes(_pmk, pmk, sizeof _pmk);
        copy_bytes(_sta, sta.data(), 6);
        copy_bytes(_bssid, bssid.data(), 6);
        copy_bytes(_snonce, snonce, sizeof _snonce);

        _gtk_length = 0;
        _step       = handshake_step::idle;
    }

    usz handshake::receive(span<const u8> frame, u8* reply, usz capacity) {
        eapol_key key;

        if (!parse_eapol_key(frame, key))
            return 0;

        if ((key.key_info & key_info_pairwise) == 0)
            return 0;

        const bool ack = (key.key_info & key_info_ack) != 0;
        const bool mic = (key.key_info & key_info_mic) != 0;

        if (ack && !mic) {
            // Message 1: the AP nonce derives the pairwise key.
            if (!derive_ptk(_pmk, span<const u8>(key.nonce, sizeof key.nonce),
                            span<const u8>(_snonce, sizeof _snonce),
                            span<const u8>(_bssid, 6),
                            span<const u8>(_sta, 6), _ptk)) {
                _step = handshake_step::failed;

                return 0;
            }

            copy_bytes(_replay, key.replay, sizeof _replay);

            eapol_key response;

            response.key_info   = static_cast<u16>(
                (key.key_info & key_info_version) | key_info_pairwise |
                key_info_mic);
            response.key_length = key.key_length;

            copy_bytes(response.replay, _replay, sizeof _replay);
            copy_bytes(response.nonce, _snonce, sizeof _snonce);

            const usz length =
                build_eapol_key(response, span<const u8>(), reply, capacity);

            if (length == 0) {
                _step = handshake_step::failed;

                return 0;
            }

            eapol_mic(_ptk + kck_offset, reply, length);
            _step = handshake_step::message_2_ready;

            return length;
        }

        if (ack && mic) {
            // Message 3: verify the MIC, unwrap the key data and install.
            u8 copy[eapol_frame_max];

            if (frame.size() > sizeof copy) {
                _step = handshake_step::failed;

                return 0;
            }

            copy_bytes(copy, frame.data(), frame.size());

            for (usz index = 0; index < eapol_mic_bytes; ++index)
                copy[eapol_mic_offset + index] = 0;

            u8 digest[sha1_bytes];

            hmac_sha1(span<const u8>(_ptk + kck_offset, eapol_mic_bytes),
                      span<const u8>(copy, frame.size()), digest);

            if (!same_bytes(digest, frame.data() + eapol_mic_offset,
                            eapol_mic_bytes)) {
                _step = handshake_step::failed;

                return 0;
            }

            copy_bytes(_replay, key.replay, sizeof _replay);

            u8              unwrapped[eapol_frame_max];
            span<const u8> data = key.data;

            if ((key.key_info & key_info_encrypted) != 0) {
                const usz length =
                    aes_unwrap(_ptk + kek_offset, key.data, unwrapped,
                               sizeof unwrapped);

                if (length == 0) {
                    _step = handshake_step::failed;

                    return 0;
                }

                data = span<const u8>(unwrapped, length);
            }

            _gtk_length = 0;

            usz at = 0;

            while (at + 2 <= data.size()) {
                const u8 type = data[at];
                const usz length = data[at + 1];

                if (at + 2 + length > data.size())
                    break;

                if (type == 0xdd && length >= 6 && data[at + 2] == 0x00 &&
                    data[at + 3] == 0x0f && data[at + 4] == 0xac &&
                    data[at + 5] == 0x01) {
                    const usz key_length = length - 6;

                    if (key_length <= gtk_max_bytes) {
                        copy_bytes(_gtk, data.data() + at + 8, key_length);
                        _gtk_length = key_length;
                    }
                }

                at += 2 + length;
            }

            eapol_key response;

            response.key_info = static_cast<u16>(
                (key.key_info & key_info_version) | key_info_pairwise |
                key_info_mic | key_info_secure);

            copy_bytes(response.replay, _replay, sizeof _replay);

            const usz length =
                build_eapol_key(response, span<const u8>(), reply, capacity);

            if (length == 0) {
                _step = handshake_step::failed;

                return 0;
            }

            eapol_mic(_ptk + kck_offset, reply, length);
            _step = handshake_step::complete;

            return length;
        }

        _step = handshake_step::failed;

        return 0;
    }
} // namespace astia::wifi
