#include "aes.hpp"

namespace astia::wifi {
    namespace {
        constexpr u8 gf_multiply(u8 left, u8 right) {
            u8 result = 0;

            for (u32 bit = 0; bit < 8; ++bit) {
                if (right & 1)
                    result ^= left;

                const bool carry = (left & 0x80) != 0;

                left = static_cast<u8>(left << 1);

                if (carry)
                    left ^= 0x1b;

                right = static_cast<u8>(right >> 1);
            }

            return result;
        }

        struct aes_tables {
            u8 sbox[256]{};
            u8 inverse[256]{};
        };

        constexpr aes_tables make_tables() {
            constexpr u8 sbox_values[256] = {
                0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b,
                0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0,
                0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7, 0xfd, 0x93, 0x26,
                0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
                0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2,
                0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
                0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed,
                0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
                0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f,
                0x50, 0x3c, 0x9f, 0xa8, 0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5,
                0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec,
                0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
                0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14,
                0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c,
                0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79, 0xe7, 0xc8, 0x37, 0x6d,
                0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
                0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f,
                0x4b, 0xbd, 0x8b, 0x8a, 0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
                0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11,
                0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
                0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f,
                0xb0, 0x54, 0xbb, 0x16,
            };

            aes_tables tables{};

            for (u32 index = 0; index < 256; ++index) {
                tables.sbox[index]                 = sbox_values[index];
                tables.inverse[sbox_values[index]] = static_cast<u8>(index);
            }

            return tables;
        }

        constexpr aes_tables tables = make_tables();

        void expand_key(const u8 key[aes_key_bytes], u8 round_keys[176]) {
            for (usz index = 0; index < aes_key_bytes; ++index) {
                round_keys[index] = key[index];
            }

            u8 temporary[4];

            for (u32 round = 1; round <= 10; ++round) {
                const usz base = round * 16;

                for (usz index = 0; index < 4; ++index) {
                    temporary[index] = round_keys[base - 4 + index];
                }

                const u8 first = temporary[0];

                temporary[0] =
                    static_cast<u8>(tables.sbox[temporary[1]] ^ (round == 1   ? 0x01
                                                                 : round == 2 ? 0x02
                                                                 : round == 3 ? 0x04
                                                                 : round == 4 ? 0x08
                                                                 : round == 5 ? 0x10
                                                                 : round == 6 ? 0x20
                                                                 : round == 7 ? 0x40
                                                                 : round == 8 ? 0x80
                                                                 : round == 9 ? 0x1b
                                                                              : 0x36));
                temporary[1] = tables.sbox[temporary[2]];
                temporary[2] = tables.sbox[temporary[3]];
                temporary[3] = tables.sbox[first];

                for (usz index = 0; index < 4; ++index) {
                    round_keys[base + index] =
                        static_cast<u8>(round_keys[base - 16 + index] ^ temporary[index]);
                }

                for (usz index = 4; index < 16; ++index) {
                    round_keys[base + index] = static_cast<u8>(
                        round_keys[base - 16 + index] ^ round_keys[base + index - 4]);
                }
            }
        }

        void add_round_key(u8 state[16], const u8* round_key) {
            for (usz index = 0; index < 16; ++index) {
                state[index] ^= round_key[index];
            }
        }

        void sub_bytes(u8 state[16], const u8 box[256]) {
            for (usz index = 0; index < 16; ++index) {
                state[index] = box[state[index]];
            }
        }

        void shift_rows(u8 state[16]) {
            u8 copy[16];

            for (usz index = 0; index < 16; ++index) {
                copy[index] = state[index];
            }

            for (usz row = 0; row < 4; ++row) {
                for (usz column = 0; column < 4; ++column) {
                    state[row + 4 * column] = copy[row + 4 * ((column + row) % 4)];
                }
            }
        }

        void inverse_shift_rows(u8 state[16]) {
            u8 copy[16];

            for (usz index = 0; index < 16; ++index) {
                copy[index] = state[index];
            }

            for (usz row = 0; row < 4; ++row) {
                for (usz column = 0; column < 4; ++column) {
                    state[row + 4 * column] = copy[row + 4 * ((column + 4 - row) % 4)];
                }
            }
        }

        void mix_columns(u8 state[16]) {
            for (usz column = 0; column < 4; ++column) {
                u8* values = state + 4 * column;

                const u8 a = values[0];
                const u8 b = values[1];
                const u8 c = values[2];
                const u8 d = values[3];

                values[0] =
                    static_cast<u8>(gf_multiply(a, 2) ^ gf_multiply(b, 3) ^ c ^ d);
                values[1] =
                    static_cast<u8>(a ^ gf_multiply(b, 2) ^ gf_multiply(c, 3) ^ d);
                values[2] =
                    static_cast<u8>(a ^ b ^ gf_multiply(c, 2) ^ gf_multiply(d, 3));
                values[3] =
                    static_cast<u8>(gf_multiply(a, 3) ^ b ^ c ^ gf_multiply(d, 2));
            }
        }

        void inverse_mix_columns(u8 state[16]) {
            for (usz column = 0; column < 4; ++column) {
                u8* values = state + 4 * column;

                const u8 a = values[0];
                const u8 b = values[1];
                const u8 c = values[2];
                const u8 d = values[3];

                values[0] = static_cast<u8>(gf_multiply(a, 14) ^ gf_multiply(b, 11) ^
                                            gf_multiply(c, 13) ^ gf_multiply(d, 9));
                values[1] = static_cast<u8>(gf_multiply(a, 9) ^ gf_multiply(b, 14) ^
                                            gf_multiply(c, 11) ^ gf_multiply(d, 13));
                values[2] = static_cast<u8>(gf_multiply(a, 13) ^ gf_multiply(b, 9) ^
                                            gf_multiply(c, 14) ^ gf_multiply(d, 11));
                values[3] = static_cast<u8>(gf_multiply(a, 11) ^ gf_multiply(b, 13) ^
                                            gf_multiply(c, 9) ^ gf_multiply(d, 14));
            }
        }
    } // namespace

    void aes_encrypt(const u8 key[aes_key_bytes], const u8 in[aes_block_bytes],
                     u8 out[aes_block_bytes]) {
        u8 round_keys[176];
        u8 state[16];

        expand_key(key, round_keys);

        for (usz index = 0; index < 16; ++index) {
            state[index] = in[index];
        }

        add_round_key(state, round_keys);

        for (u32 round = 1; round <= 10; ++round) {
            sub_bytes(state, tables.sbox);
            shift_rows(state);

            if (round != 10)
                mix_columns(state);

            add_round_key(state, round_keys + round * 16);
        }

        for (usz index = 0; index < 16; ++index) {
            out[index] = state[index];
        }
    }

    void aes_decrypt(const u8 key[aes_key_bytes], const u8 in[aes_block_bytes],
                     u8 out[aes_block_bytes]) {
        u8 round_keys[176];
        u8 state[16];

        expand_key(key, round_keys);

        for (usz index = 0; index < 16; ++index) {
            state[index] = in[index];
        }

        add_round_key(state, round_keys + 160);

        for (u32 round = 9; round >= 1; --round) {
            inverse_shift_rows(state);
            sub_bytes(state, tables.inverse);
            add_round_key(state, round_keys + round * 16);
            inverse_mix_columns(state);
        }

        inverse_shift_rows(state);
        sub_bytes(state, tables.inverse);
        add_round_key(state, round_keys);

        for (usz index = 0; index < 16; ++index) {
            out[index] = state[index];
        }
    }

    usz aes_wrap(const u8 kek[aes_key_bytes], span<const u8> key, u8* out, usz capacity) {
        if (key.size() < 16 || key.size() % 8 != 0 || capacity < key.size() + 8)
            return 0;

        const usz blocks = key.size() / 8;

        u8 a[8] = {0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6};

        u8 r[64 * 8];

        if (blocks * 8 > sizeof r)
            return 0;

        for (usz index = 0; index < blocks * 8; ++index) {
            r[index] = key[index];
        }

        for (u32 round = 0; round < 6; ++round) {
            for (usz block = 1; block <= blocks; ++block) {
                const u32 t = round * static_cast<u32>(blocks) + static_cast<u32>(block);
                u8        input[16];
                u8        output[16];

                for (usz index = 0; index < 8; ++index) {
                    input[index] = a[index];
                }

                for (usz index = 0; index < 8; ++index) {
                    input[8 + index] = r[(block - 1) * 8 + index];
                }

                aes_encrypt(kek, input, output);

                for (usz index = 0; index < 8; ++index) {
                    a[index] = output[index];
                }

                a[7] ^= static_cast<u8>(t);
                a[6] ^= static_cast<u8>(t >> 8);
                a[5] ^= static_cast<u8>(t >> 16);
                a[4] ^= static_cast<u8>(t >> 24);

                for (usz index = 0; index < 8; ++index) {
                    r[(block - 1) * 8 + index] = output[8 + index];
                }
            }
        }

        for (usz index = 0; index < 8; ++index) {
            out[index] = a[index];
        }

        for (usz index = 0; index < blocks * 8; ++index) {
            out[8 + index] = r[index];
        }

        return key.size() + 8;
    }

    usz aes_unwrap(const u8 kek[aes_key_bytes], span<const u8> wrapped, u8* out,
                   usz capacity) {
        if (wrapped.size() < 16 || wrapped.size() % 8 != 0)
            return 0;

        const usz blocks = wrapped.size() / 8 - 1;

        if (blocks * 8 > capacity)
            return 0;

        u8 a[8];

        for (usz index = 0; index < 8; ++index) {
            a[index] = wrapped[index];
        }

        u8 r[64 * 8];

        if (blocks * 8 > sizeof r)
            return 0;

        for (usz index = 0; index < blocks * 8; ++index) {
            r[index] = wrapped[8 + index];
        }

        for (i32 round = 5; round >= 0; --round) {
            for (usz block = blocks; block != 0; --block) {
                const u32 t = static_cast<u32>(round) * static_cast<u32>(blocks) +
                              static_cast<u32>(block);
                u8 input[16];
                u8 output[16];

                for (usz index = 0; index < 8; ++index) {
                    input[index] = a[index];
                }

                input[7] ^= static_cast<u8>(t);
                input[6] ^= static_cast<u8>(t >> 8);
                input[5] ^= static_cast<u8>(t >> 16);
                input[4] ^= static_cast<u8>(t >> 24);

                for (usz index = 0; index < 8; ++index) {
                    input[8 + index] = r[(block - 1) * 8 + index];
                }

                aes_decrypt(kek, input, output);

                for (usz index = 0; index < 8; ++index) {
                    a[index] = output[index];
                }

                for (usz index = 0; index < 8; ++index) {
                    r[(block - 1) * 8 + index] = output[8 + index];
                }
            }
        }

        const u8 expected[8] = {0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6};

        for (usz index = 0; index < 8; ++index) {
            if (a[index] != expected[index])
                return 0;
        }

        for (usz index = 0; index < blocks * 8; ++index) {
            out[index] = r[index];
        }

        return blocks * 8;
    }
} // namespace astia::wifi
