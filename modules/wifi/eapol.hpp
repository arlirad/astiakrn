#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

namespace astia::wifi {
    /*
     * EAPOL-Key frames (IEEE 802.11i / 802.1X):
     *
     *   EAPOL header: version(1) type(1) body_length(2, big endian)
     *   key body:     descriptor(1) key_info(2) key_length(2) replay(8)
     *                 nonce(32) iv(16) rsc(8) id(8) mic(16) data_length(2)
     *                 data[]
     */
    inline constexpr usz eapol_header_bytes   = 4;
    inline constexpr usz eapol_key_body_bytes  = 95;
    inline constexpr usz eapol_nonce_bytes     = 32;
    inline constexpr usz eapol_mic_bytes       = 16;
    inline constexpr usz eapol_mic_offset      = 81;
    inline constexpr usz eapol_data_offset     = 99;

    inline constexpr u8 eapol_type_key      = 3;
    inline constexpr u8 key_descriptor_rsn  = 2;

    enum key_info_mask : u16 {
        key_info_version   = 0x0007,
        key_info_pairwise  = 0x0008,
        key_info_install   = 0x0040,
        key_info_ack       = 0x0080,
        key_info_mic       = 0x0100,
        key_info_secure    = 0x0200,
        key_info_error     = 0x0400,
        key_info_request   = 0x0800,
        key_info_encrypted = 0x1000,
    };

    struct eapol_key {
        u16            key_info   = 0;
        u16            key_length = 0;
        u8             replay[8]{};
        u8             nonce[eapol_nonce_bytes]{};
        span<const u8> data;
    };

    bool parse_eapol_key(span<const u8> frame, eapol_key& out);

    /// Build a frame with the MIC field zeroed.  Returns the frame length,
    /// or 0 when `capacity` is too small.
    usz build_eapol_key(const eapol_key& key, span<const u8> data, u8* out,
                       usz capacity);

    /// Zero the MIC field, compute HMAC-SHA1 over the frame with KCK and
    /// store the first 16 bytes back into the frame.
    void eapol_mic(const u8 kck[eapol_mic_bytes], u8* frame, usz length);
} // namespace astia::wifi
