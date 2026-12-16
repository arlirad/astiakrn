#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

namespace astia::wifi {
    /*
     * WPA2-PSK key derivation, the core of the future wpad supplicant:
     *
     *   PMK = PBKDF2-HMAC-SHA1(passphrase, ssid, 4096, 32)
     *   PTK = PRF-384/512(PMK, "Pairwise key expansion",
     *                     min(bssid, sta) || max(bssid, sta) ||
     *                     min(anonce, snonce) || max(anonce, snonce))
     */
    inline constexpr usz sha1_bytes = 20;
    inline constexpr usz pmk_bytes  = 32;
    inline constexpr usz ptk_bytes  = 48; // CCMP: KCK 16 | KEK 16 | TK 16

    inline constexpr usz kck_offset        = 0;
    inline constexpr usz kek_offset        = 16;
    inline constexpr usz tk_offset         = 32;
    inline constexpr u32 pbkdf2_iterations = 4096;

    void sha1(span<const u8> data, u8 out[sha1_bytes]);
    void hmac_sha1(span<const u8> key, span<const u8> data, u8 out[sha1_bytes]);

    /// Passphrase -> PMK.  False when the passphrase is outside 8..63 bytes.
    bool derive_pmk(span<const u8> passphrase, span<const u8> ssid, u8 out[pmk_bytes],
                    u32 iterations = pbkdf2_iterations);

    /// PMK + nonces + addresses -> PTK.
    bool derive_ptk(const u8 pmk[pmk_bytes], span<const u8> anonce, span<const u8> snonce,
                    span<const u8> bssid, span<const u8> sta, u8 ptk[ptk_bytes]);
} // namespace astia::wifi
