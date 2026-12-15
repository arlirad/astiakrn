#include "wpa2.hpp"

namespace astia::wifi {
    namespace {
        u32 rotate_left(u32 value, u32 count) {
            return (value << count) | (value >> (32 - count));
        }

        u32 read_be32(const u8* data) {
            return (static_cast<u32>(data[0]) << 24) | (static_cast<u32>(data[1]) << 16) |
                   (static_cast<u32>(data[2]) << 8) | static_cast<u32>(data[3]);
        }

        void write_be32(u8* data, u32 value) {
            data[0] = static_cast<u8>(value >> 24);
            data[1] = static_cast<u8>(value >> 16);
            data[2] = static_cast<u8>(value >> 8);
            data[3] = static_cast<u8>(value);
        }

        struct sha1_state {
            u32 h[5]{0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
            u8  block[64]{};
            usz used   = 0;
            u64 length = 0;
        };

        void sha1_block(sha1_state& state) {
            u32 words[80];

            for (usz index = 0; index < 16; ++index) {
                words[index] = read_be32(state.block + index * 4);
            }

            for (usz index = 16; index < 80; ++index) {
                words[index] = rotate_left(words[index - 3] ^ words[index - 8] ^
                                               words[index - 14] ^ words[index - 16],
                                           1);
            }

            u32 a = state.h[0];
            u32 b = state.h[1];
            u32 c = state.h[2];
            u32 d = state.h[3];
            u32 e = state.h[4];

            for (usz index = 0; index < 80; ++index) {
                u32 f = 0;
                u32 k = 0;

                if (index < 20) {
                    f = (b & c) | (~b & d);
                    k = 0x5a827999;
                }
                else if (index < 40) {
                    f = b ^ c ^ d;
                    k = 0x6ed9eba1;
                }
                else if (index < 60) {
                    f = (b & c) | (b & d) | (c & d);
                    k = 0x8f1bbcdc;
                }
                else {
                    f = b ^ c ^ d;
                    k = 0xca62c1d6;
                }

                const u32 temporary = rotate_left(a, 5) + f + e + k + words[index];

                e = d;
                d = c;
                c = rotate_left(b, 30);
                b = a;
                a = temporary;
            }

            state.h[0] += a;
            state.h[1] += b;
            state.h[2] += c;
            state.h[3] += d;
            state.h[4] += e;
        }

        void sha1_update(sha1_state& state, span<const u8> data) {
            state.length += data.size();

            for (usz index = 0; index < data.size(); ++index) {
                state.block[state.used++] = data[index];

                if (state.used == sizeof state.block) {
                    sha1_block(state);

                    state.used = 0;
                }
            }
        }

        void sha1_final(sha1_state& state, u8 out[sha1_bytes]) {
            const u64 bits = state.length * 8;

            state.block[state.used++] = 0x80;

            if (state.used > 56) {
                while (state.used < 64) {
                    state.block[state.used++] = 0;
                }

                sha1_block(state);

                state.used = 0;
            }

            while (state.used < 56) {
                state.block[state.used++] = 0;
            }

            write_be32(state.block + 56, static_cast<u32>(bits >> 32));
            write_be32(state.block + 60, static_cast<u32>(bits));

            sha1_block(state);

            for (usz index = 0; index < 5; ++index) {
                write_be32(out + index * 4, state.h[index]);
            }
        }
    } // namespace

    void sha1(span<const u8> data, u8 out[sha1_bytes]) {
        sha1_state state;

        sha1_update(state, data);
        sha1_final(state, out);
    }

    void hmac_sha1(span<const u8> key, span<const u8> data, u8 out[sha1_bytes]) {
        u8 normalized[64]{};

        if (key.size() > sizeof normalized) {
            sha1(key, normalized);
        }
        else {
            for (usz index = 0; index < key.size(); ++index) {
                normalized[index] = key[index];
            }
        }

        u8 inner_pad[64];
        u8 outer_pad[64];

        for (usz index = 0; index < sizeof normalized; ++index) {
            inner_pad[index] = normalized[index] ^ 0x36;
            outer_pad[index] = normalized[index] ^ 0x5c;
        }

        sha1_state state;

        sha1_update(state, span<const u8>(inner_pad, sizeof inner_pad));
        sha1_update(state, data);

        u8 inner[sha1_bytes];

        sha1_final(state, inner);

        sha1_state outer;

        sha1_update(outer, span<const u8>(outer_pad, sizeof outer_pad));
        sha1_update(outer, span<const u8>(inner, sizeof inner));

        sha1_final(outer, out);
    }

    bool derive_pmk(span<const u8> passphrase, span<const u8> ssid, u8 out[pmk_bytes],
                    u32 iterations) {
        if (passphrase.size() < 8 || passphrase.size() > 63 || ssid.size() > 32 ||
            iterations == 0)
            return false;

        for (u32 block = 1; block <= 2; ++block) {
            u8  salt[36];
            usz salt_length = 0;

            for (usz index = 0; index < ssid.size(); ++index) {
                salt[salt_length++] = ssid[index];
            }

            salt[salt_length++] = static_cast<u8>(block >> 24);
            salt[salt_length++] = static_cast<u8>(block >> 16);
            salt[salt_length++] = static_cast<u8>(block >> 8);
            salt[salt_length++] = static_cast<u8>(block);

            u8 u[sha1_bytes];
            u8 t[sha1_bytes];

            hmac_sha1(passphrase, span<const u8>(salt, salt_length), u);

            for (usz index = 0; index < sizeof u; ++index) {
                t[index] = u[index];
            }

            for (u32 round = 1; round < iterations; ++round) {
                hmac_sha1(passphrase, span<const u8>(u, sizeof u), u);

                for (usz index = 0; index < sizeof u; ++index) {
                    t[index] ^= u[index];
                }
            }

            for (usz index = 0; index < sizeof t; ++index) {
                const usz target = (block - 1) * sizeof t + index;
                if (target < pmk_bytes)
                    out[target] = t[index];
            }
        }

        return true;
    }

    bool derive_ptk(const u8 pmk[pmk_bytes], span<const u8> anonce, span<const u8> snonce,
                    span<const u8> bssid, span<const u8> sta, u8 ptk[ptk_bytes]) {
        if (anonce.size() != 32 || snonce.size() != 32 || bssid.size() != 6 ||
            sta.size() != 6)
            return false;

        const auto comes_before = [](span<const u8> left, span<const u8> right) {
            for (usz index = 0; index < left.size() && index < right.size(); ++index) {
                if (left[index] != right[index])
                    return left[index] < right[index];
            }

            return left.size() < right.size();
        };

        const char label[] = "Pairwise key expansion";
        u8         data[12 + 64];
        usz        length = 0;

        const span<const u8> lower_address  = comes_before(bssid, sta) ? bssid : sta;
        const span<const u8> higher_address = comes_before(bssid, sta) ? sta : bssid;

        for (usz index = 0; index < 6; ++index) {
            data[length++] = lower_address[index];
        }

        for (usz index = 0; index < 6; ++index) {
            data[length++] = higher_address[index];
        }

        const span<const u8> lower_nonce = comes_before(anonce, snonce) ? anonce : snonce;
        const span<const u8> higher_nonce =
            comes_before(anonce, snonce) ? snonce : anonce;

        for (usz index = 0; index < 32; ++index) {
            data[length++] = lower_nonce[index];
        }

        for (usz index = 0; index < 32; ++index) {
            data[length++] = higher_nonce[index];
        }

        usz produced = 0;

        for (u8 counter = 0; produced < ptk_bytes; ++counter) {
            u8  message[1 + 32 + sizeof data + 1];
            usz at = 0;

            for (usz index = 0; label[index] != '\0'; ++index) {
                message[at++] = static_cast<u8>(label[index]);
            }

            message[at++] = 0;

            for (usz index = 0; index < length; ++index) {
                message[at++] = data[index];
            }

            message[at++] = counter;

            u8 digest[sha1_bytes];

            hmac_sha1(span<const u8>(pmk, pmk_bytes), span<const u8>(message, at),
                      digest);

            for (usz index = 0; index < sizeof digest && produced < ptk_bytes; ++index) {
                ptk[produced++] = digest[index];
            }
        }

        return true;
    }
} // namespace astia::wifi
