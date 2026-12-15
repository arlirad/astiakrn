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

        constexpr u8 gf_power(u8 value, u32 exponent) {
            u8 result = 1;

            for (u32 bit = 0; bit < exponent; ++bit)
                result = gf_multiply(result, value);

            return result;
        }

        constexpr u8 rotate_byte(u8 value, u32 count) {
            return static_cast<u8>((value << count) | (value >> (8 - count)));
        }

        struct aes_tables {
            u8 sbox[256]{};
            u8 inverse[256]{};
        };

        constexpr aes_tables make_tables() {
            aes_tables tables{};

            for (u32 index = 0; index < 256; ++index) {
                const u8 inverse =
                    index == 0 ? 0 : gf_power(static_cast<u8>(index), 254);
                const u8 substituted =
                    static_cast<u8>(inverse ^ rotate_byte(inverse, 1) ^
                                    rotate_byte(inverse, 2) ^
                                    rotate_byte(inverse, 3) ^
                                    rotate_byte(inverse, 4) ^ 0x63);

                tables.sbox[index] = substituted;
                tables.inverse[substituted] = static_cast<u8>(index);
            }

            return tables;
        }

        constexpr aes_tables tables = make_tables();

        void expand_key(const u8 key[aes_key_bytes], u8 round_keys[176]) {
            for (usz index = 0; index < aes_key_bytes; ++index)
                round_keys[index] = key[index];

            u8 temporary[4];

            for (u32 round = 1; round <= 10; ++round) {
                const usz base = round * 16;

                for (usz index = 0; index < 4; ++index)
                    temporary[index] = round_keys[base - 4 + index];

                const u8 first = temporary[0];

                temporary[0] = static_cast<u8>(tables.sbox[temporary[1]] ^
                                              (round == 1 ? 0x01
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

                for (usz index = 0; index < 4; ++index)
                    round_keys[base + index] =
                        static_cast<u8>(round_keys[base - 16 + index] ^
                                        temporary[index]);

                for (usz index = 4; index < 16; ++index)
                    round_keys[base + index] =
                        static_cast<u8>(round_keys[base - 16 + index] ^
                                        round_keys[base + index - 4]);
            }
        }

        void add_round_key(u8 state[16], const u8* round_key) {
            for (usz index = 0; index < 16; ++index)
                state[index] ^= round_key[index];
        }

        void sub_bytes(u8 state[16], const u8 box[256]) {
            for (usz index = 0; index < 16; ++index)
                state[index] = box[state[index]];
        }

        void shift_rows(u8 state[16]) {
            u8 copy[16];

            for (usz index = 0; index < 16; ++index)
                copy[index] = state[index];

            for (usz row = 0; row < 4; ++row) {
                for (usz column = 0; column < 4; ++column)
                    state[row + 4 * column] = copy[row + 4 * ((column + row) % 4)];
            }
        }

        void inverse_shift_rows(u8 state[16]) {
            u8 copy[16];

            for (usz index = 0; index < 16; ++index)
                copy[index] = state[index];

            for (usz row = 0; row < 4; ++row) {
                for (usz column = 0; column < 4; ++column)
                    state[row + 4 * column] =
                        copy[row + 4 * ((column + 4 - row) % 4)];
            }
        }

        void mix_columns(u8 state[16]) {
            for (usz column = 0; column < 4; ++column) {
                u8* values = state + 4 * column;
                const u8 a = values[0];
                const u8 b = values[1];
                const u8 c = values[2];
                const u8 d = values[3];

                values[0] = static_cast<u8>(gf_multiply(a, 2) ^ gf_multiply(b, 3) ^ c ^ d);
                values[1] = static_cast<u8>(a ^ gf_multiply(b, 2) ^ gf_multiply(c, 3) ^ d);
                values[2] = static_cast<u8>(a ^ b ^ gf_multiply(c, 2) ^ gf_multiply(d, 3));
                values[3] = static_cast<u8>(gf_multiply(a, 3) ^ b ^ c ^ gf_multiply(d, 2));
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

        for (usz index = 0; index < 16; ++index)
            state[index] = in[index];

        add_round_key(state, round_keys);

        for (u32 round = 1; round <= 10; ++round) {
            sub_bytes(state, tables.sbox);
            shift_rows(state);

            if (round != 10)
                mix_columns(state);

            add_round_key(state, round_keys + round * 16);
        }

        for (usz index = 0; index < 16; ++index)
            out[index] = state[index];
    }

    void aes_decrypt(const u8 key[aes_key_bytes], const u8 in[aes_block_bytes],
                     u8 out[aes_block_bytes]) {
        u8 round_keys[176];
        u8 state[16];

        expand_key(key, round_keys);

        for (usz index = 0; index < 16; ++index)
            state[index] = in[index];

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

        for (usz index = 0; index < 16; ++index)
            out[index] = state[index];
    }

    usz aes_unwrap(const u8 kek[aes_key_bytes], span<const u8> wrapped, u8* out,
                   usz capacity) {
        if (wrapped.size() < 16 || wrapped.size() % 8 != 0)
            return 0;

        const usz blocks = wrapped.size() / 8 - 1;

        if (blocks * 8 > capacity)
            return 0;

        u8 a[8];

        for (usz index = 0; index < 8; ++index)
            a[index] = wrapped[index];

        u8 r[64 * 8];

        if (blocks * 8 > sizeof r)
            return 0;

        for (usz index = 0; index < blocks * 8; ++index)
            r[index] = wrapped[8 + index];

        for (i32 round = 5; round >= 0; --round) {
            for (usz block = blocks; block != 0; --block) {
                const u32 t = static_cast<u32>(round) *
                                  static_cast<u32>(blocks) +
                              static_cast<u32>(block);
                u8 input[16];
                u8 output[16];

                for (usz index = 0; index < 8; ++index)
                    input[index] = a[index];

                input[7] ^= static_cast<u8>(t);
                input[6] ^= static_cast<u8>(t >> 8);
                input[5] ^= static_cast<u8>(t >> 16);
                input[4] ^= static_cast<u8>(t >> 24);

                for (usz index = 0; index < 8; ++index)
                    input[8 + index] = r[(block - 1) * 8 + index];

                aes_decrypt(kek, input, output);

                for (usz index = 0; index < 8; ++index)
                    a[index] = output[index];

                for (usz index = 0; index < 8; ++index)
                    r[(block - 1) * 8 + index] = output[8 + index];
            }
        }

        const u8 expected[8] = {0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6, 0xa6};

        for (usz index = 0; index < 8; ++index) {
            if (a[index] != expected[index])
                return 0;
        }

        for (usz index = 0; index < blocks * 8; ++index)
            out[index] = r[index];

        return blocks * 8;
    }
} // namespace astia::wifi
