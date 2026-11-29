#include "ext4_hash.hpp"

namespace astia::ext4 {
    namespace {
        constexpr u32 tea_delta = 0x9E3779B9;
        constexpr u32 md4_k2    = 013240474631u;
        constexpr u32 md4_k3    = 015666365641u;

        u32 rotate_left(u32 value, u32 bits) {
            return (value << bits) | (value >> (32 - bits));
        }

        void tea_transform(u32 buf[4], const u32 in[4]) {
            u32 sum = 0;
            u32 b0  = buf[0];
            u32 b1  = buf[1];

            for (u32 round = 0; round < 16; ++round) {
                sum += tea_delta;
                b0 += ((b1 << 4) + in[0]) ^ (b1 + sum) ^ ((b1 >> 5) + in[1]);
                b1 += ((b0 << 4) + in[2]) ^ (b0 + sum) ^ ((b0 >> 5) + in[3]);
            }

            buf[0] += b0;
            buf[1] += b1;
        }

        u32 md4_f(u32 x, u32 y, u32 z) {
            return z ^ (x & (y ^ z));
        }

        u32 md4_g(u32 x, u32 y, u32 z) {
            return (x & y) + ((x ^ y) & z);
        }

        u32 md4_h(u32 x, u32 y, u32 z) {
            return x ^ y ^ z;
        }

        template <typename fn_type>
        void md4_round(u32& a, u32 b, u32 c, u32 d, u32 x, u32 shift, fn_type fn) {
            a = rotate_left(a + fn(b, c, d) + x, shift);
        }

        u32 half_md4_transform(u32 buf[4], const u32 in[8]) {
            u32 a = buf[0];
            u32 b = buf[1];
            u32 c = buf[2];
            u32 d = buf[3];

            md4_round(a, b, c, d, in[0], 3, md4_f);
            md4_round(d, a, b, c, in[1], 7, md4_f);
            md4_round(c, d, a, b, in[2], 11, md4_f);
            md4_round(b, c, d, a, in[3], 19, md4_f);
            md4_round(a, b, c, d, in[4], 3, md4_f);
            md4_round(d, a, b, c, in[5], 7, md4_f);
            md4_round(c, d, a, b, in[6], 11, md4_f);
            md4_round(b, c, d, a, in[7], 19, md4_f);

            md4_round(a, b, c, d, in[1] + md4_k2, 3, md4_g);
            md4_round(d, a, b, c, in[3] + md4_k2, 5, md4_g);
            md4_round(c, d, a, b, in[5] + md4_k2, 9, md4_g);
            md4_round(b, c, d, a, in[7] + md4_k2, 13, md4_g);
            md4_round(a, b, c, d, in[0] + md4_k2, 3, md4_g);
            md4_round(d, a, b, c, in[2] + md4_k2, 5, md4_g);
            md4_round(c, d, a, b, in[4] + md4_k2, 9, md4_g);
            md4_round(b, c, d, a, in[6] + md4_k2, 13, md4_g);

            md4_round(a, b, c, d, in[3] + md4_k3, 3, md4_h);
            md4_round(d, a, b, c, in[7] + md4_k3, 9, md4_h);
            md4_round(c, d, a, b, in[2] + md4_k3, 11, md4_h);
            md4_round(b, c, d, a, in[6] + md4_k3, 15, md4_h);
            md4_round(a, b, c, d, in[1] + md4_k3, 3, md4_h);
            md4_round(d, a, b, c, in[5] + md4_k3, 9, md4_h);
            md4_round(c, d, a, b, in[0] + md4_k3, 11, md4_h);
            md4_round(b, c, d, a, in[4] + md4_k3, 15, md4_h);

            buf[0] += a;
            buf[1] += b;
            buf[2] += c;
            buf[3] += d;

            return buf[1];
        }

        u32 signed_byte(const char* name, u32 index) {
            return static_cast<u32>(static_cast<i32>(static_cast<i8>(name[index])));
        }

        u32 unsigned_byte(const char* name, u32 index) {
            return static_cast<u8>(name[index]);
        }

        void str2hashbuf_signed(const char* msg, i32 length, u32* buf, i32 num) {
            u32 pad = static_cast<u32>(length) | (static_cast<u32>(length) << 8);

            pad |= pad << 16;

            if (length > num * 4)
                length = num * 4;

            i32 index = 0;

            while (length >= 4) {
                const u32 value = (signed_byte(msg, static_cast<u32>(index)) << 24) +
                                  (signed_byte(msg, static_cast<u32>(index + 1)) << 16) +
                                  (signed_byte(msg, static_cast<u32>(index + 2)) << 8) +
                                  signed_byte(msg, static_cast<u32>(index + 3));

                *buf++ = value;
                index += 4;
                length -= 4;

                --num;
            }

            u32 value = pad;

            for (i32 i = 0; i < length; ++i) {
                value = signed_byte(msg, static_cast<u32>(index + i)) + (value << 8);
            }

            if (--num >= 0)
                *buf++ = value;

            while (--num >= 0) {
                *buf++ = pad;
            }
        }

        void str2hashbuf_unsigned(const char* msg, i32 length, u32* buf, i32 num) {
            u32 pad = static_cast<u32>(length) | (static_cast<u32>(length) << 8);

            pad |= pad << 16;

            if (length > num * 4)
                length = num * 4;

            i32 index = 0;

            while (length >= 4) {
                const u32 value =
                    (unsigned_byte(msg, static_cast<u32>(index)) << 24) |
                    (unsigned_byte(msg, static_cast<u32>(index + 1)) << 16) |
                    (unsigned_byte(msg, static_cast<u32>(index + 2)) << 8) |
                    unsigned_byte(msg, static_cast<u32>(index + 3));

                *buf++ = value;
                index += 4;
                length -= 4;

                --num;
            }

            u32 value = pad;

            for (i32 i = 0; i < length; ++i) {
                value = unsigned_byte(msg, static_cast<u32>(index + i)) + (value << 8);
            }

            if (--num >= 0)
                *buf++ = value;

            while (--num >= 0) {
                *buf++ = pad;
            }
        }

        u32 legacy_hash_signed(const char* name, u32 length) {
            u32 hash0 = 0x12a3fe2d;
            u32 hash1 = 0x37abe8f9;

            for (u32 i = 0; i < length; ++i) {
                u32 hash =
                    hash1 +
                    (hash0 ^ (static_cast<i32>(static_cast<i8>(name[i])) * 7152373));

                if ((hash & 0x80000000u) != 0)
                    hash -= 0x7fffffffu;

                hash1 = hash0;
                hash0 = hash;
            }

            return hash0 << 1;
        }

        u32 legacy_hash_unsigned(const char* name, u32 length) {
            u32 hash0 = 0x12a3fe2d;
            u32 hash1 = 0x37abe8f9;

            for (u32 i = 0; i < length; ++i) {
                u32 hash =
                    hash1 +
                    (hash0 ^ (static_cast<u32>(static_cast<u8>(name[i])) * 7152373));

                if ((hash & 0x80000000u) != 0)
                    hash -= 0x7fffffffu;

                hash1 = hash0;
                hash0 = hash;
            }

            return hash0 << 1;
        }

        void seed_buffer(const volume& v, u32 buf[4]) {
            buf[0] = 0x67452301;
            buf[1] = 0xefcdab89;
            buf[2] = 0x98badcfe;
            buf[3] = 0x10325476;

            for (u32 i = 0; i < 4; ++i) {
                if (v.sb().hash_seed(i) != 0) {
                    for (u32 j = 0; j < 4; ++j) {
                        buf[j] = v.sb().hash_seed(j);
                    }

                    return;
                }
            }
        }
    } // namespace

    bool directory_hash_supported(u8 version) {
        return version <= 5;
    }

    u8 effective_hash_version(u8 stored_version, u32 flags) {
        if (stored_version <= 2 && (flags & superblock_flag_unsigned_hash) != 0)
            return static_cast<u8>(stored_version + 3);

        return stored_version;
    }

    u32 directory_hash(const volume& v, const char* name, u32 length, u8 stored_version,
                       u32 flags) {
        const u8 version = effective_hash_version(stored_version, flags);

        if (name == nullptr || length == 0 || length > 255 || version > 5)
            return 0;

        u32        hash = 0;
        u32        buf[4];
        u32        in[8];
        const u32  words         = version == 1 || version == 4 ? 8 : 4;
        const bool unsigned_hash = version >= 3;

        seed_buffer(v, buf);

        if (version == 0 || version == 3) {
            hash = version == 0 ? legacy_hash_signed(name, length)
                                : legacy_hash_unsigned(name, length);
        }
        else {
            i32 remaining = static_cast<i32>(length);
            u32 offset    = 0;

            while (remaining > 0) {
                if (version == 1 || version == 4) {
                    if (unsigned_hash)
                        str2hashbuf_unsigned(name + offset, remaining, in, 8);
                    else
                        str2hashbuf_signed(name + offset, remaining, in, 8);

                    hash = half_md4_transform(buf, in);
                }
                else {
                    if (unsigned_hash)
                        str2hashbuf_unsigned(name + offset, remaining, in, 4);
                    else
                        str2hashbuf_signed(name + offset, remaining, in, 4);

                    tea_transform(buf, in);

                    hash = buf[0];
                }

                remaining -= static_cast<i32>(words * 4);
                offset += words * 4;
            }
        }

        hash &= ~u32{1};
        if (hash == 0xfffffffeu)
            hash = 0xfffffffcu;

        return hash;
    }
} // namespace astia::ext4
