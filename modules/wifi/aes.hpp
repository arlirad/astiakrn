#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

namespace astia::wifi {
    inline constexpr usz aes_block_bytes = 16;
    inline constexpr usz aes_key_bytes   = 16;

    /// AES-128 single block, FIPS-197.
    void aes_encrypt(const u8 key[aes_key_bytes], const u8 in[aes_block_bytes],
                     u8 out[aes_block_bytes]);
    void aes_decrypt(const u8 key[aes_key_bytes], const u8 in[aes_block_bytes],
                     u8 out[aes_block_bytes]);

    /// RFC 3394 AES key unwrap: `wrapped` is the KEK-wrapped key (multiple of
    /// 8 bytes plus 8).  Returns the unwrapped length, or 0 on failure.
    usz aes_unwrap(const u8 kek[aes_key_bytes], span<const u8> wrapped, u8* out,
                   usz capacity);

    /// RFC 3394 AES key wrap.  Returns the wrapped length, or 0 when the key
    /// is not a whole number of 64-bit blocks or `capacity` is too small.
    usz aes_wrap(const u8 kek[aes_key_bytes], span<const u8> key, u8* out, usz capacity);
} // namespace astia::wifi
