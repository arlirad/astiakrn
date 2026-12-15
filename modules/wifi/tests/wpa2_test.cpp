#include "aes.hpp"
#include "eapol.hpp"
#include "handshake.hpp"
#include "wpa2.hpp"

#include <cstdio>

namespace {
    using astia::span;
    using astia::u8;
    using astia::usz;
    using namespace astia::wifi;

    int failures = 0;

    void check(bool condition, const char* text) {
        if (condition)
            return;

        std::printf("FAIL %s\n", text);
        ++failures;
    }

    u8 hex_digit(char value) {
        if (value >= '0' && value <= '9')
            return static_cast<u8>(value - '0');

        return static_cast<u8>(value - 'a' + 10);
    }

    bool equals_hex(const u8* data, usz length, const char* text) {
        for (usz index = 0; index < length; ++index) {
            const u8 expected = static_cast<u8>(hex_digit(text[index * 2]) << 4 |
                                                hex_digit(text[index * 2 + 1]));

            if (data[index] != expected)
                return false;
        }

        return true;
    }

    void parse_hex(const char* text, u8* out, usz length) {
        for (usz index = 0; index < length; ++index) {
            out[index] = static_cast<u8>(hex_digit(text[index * 2]) << 4 |
                                         hex_digit(text[index * 2 + 1]));
        }
    }

    span<const u8> bytes(const char* text, usz length) {
        return span<const u8>(reinterpret_cast<const u8*>(text), length);
    }

    void test_sha1() {
        u8 digest[sha1_bytes];

        sha1(bytes("abc", 3), digest);
        check(
            equals_hex(digest, sizeof digest, "a9993e364706816aba3e25717850c26c9cd0d89d"),
            "sha1 of abc");

        sha1(span<const u8>(), digest);
        check(
            equals_hex(digest, sizeof digest, "da39a3ee5e6b4b0d3255bfef95601890afd80709"),
            "sha1 of empty input");
    }

    void test_hmac() {
        u8 digest[sha1_bytes];

        const char* key  = "Jefe";
        const char* data = "what do ya want for nothing?";

        hmac_sha1(bytes(key, 4), bytes(data, 28), digest);
        check(
            equals_hex(digest, sizeof digest, "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79"),
            "hmac-sha1 RFC 2202 case 2");
    }

    void test_pmk() {
        u8 pmk[pmk_bytes];

        check(derive_pmk(bytes("password", 8), bytes("IEEE", 4), pmk), "pmk derives");
        check(equals_hex(
                  pmk, sizeof pmk,
                  "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e"),
              "802.11i PMK vector");

        check(!derive_pmk(bytes("short", 5), bytes("IEEE", 4), pmk),
              "short passphrase is rejected");
    }

    void test_ptk() {
        u8 pmk[pmk_bytes];

        (void) derive_pmk(bytes("password", 8), bytes("IEEE", 4), pmk);

        u8 anonce[32];
        u8 snonce[32];
        u8 bssid[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
        u8 sta[6]   = {0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb};

        for (usz index = 0; index < 32; ++index) {
            anonce[index] = static_cast<u8>(index);
            snonce[index] = static_cast<u8>(0xff - index);
        }

        u8 first[ptk_bytes];
        u8 second[ptk_bytes];

        check(derive_ptk(pmk, span<const u8>(anonce, 32), span<const u8>(snonce, 32),
                         span<const u8>(bssid, 6), span<const u8>(sta, 6), first),
              "ptk derives");
        check(derive_ptk(pmk, span<const u8>(anonce, 32), span<const u8>(snonce, 32),
                         span<const u8>(bssid, 6), span<const u8>(sta, 6), second),
              "ptk derives again");

        bool same = true;

        for (usz index = 0; index < ptk_bytes; ++index) {
            if (first[index] != second[index])
                same = false;
        }

        check(same, "ptk is deterministic");
        check(!derive_ptk(pmk, span<const u8>(anonce, 16), span<const u8>(snonce, 32),
                          span<const u8>(bssid, 6), span<const u8>(sta, 6), second),
              "short nonce is rejected");
    }

    void test_aes() {
        u8 key[aes_key_bytes];
        u8 plain[aes_block_bytes];
        u8 cipher[aes_block_bytes];
        u8 roundtrip[aes_block_bytes];

        parse_hex("000102030405060708090a0b0c0d0e0f", key, sizeof key);
        parse_hex("00112233445566778899aabbccddeeff", plain, sizeof plain);

        aes_encrypt(key, plain, cipher);
        check(equals_hex(cipher, sizeof cipher, "69c4e0d86a7b0430d8cdb78070b4c55a"),
              "AES-128 FIPS-197 encryption");

        aes_decrypt(key, cipher, roundtrip);
        check(equals_hex(roundtrip, sizeof roundtrip, "00112233445566778899aabbccddeeff"),
              "AES-128 decryption");
    }

    void test_unwrap() {
        u8 kek[aes_key_bytes];
        u8 wrapped[24];
        u8 out[16];

        parse_hex("000102030405060708090a0b0c0d0e0f", kek, sizeof kek);
        parse_hex("1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5", wrapped,
                  sizeof wrapped);

        const usz length =
            aes_unwrap(kek, span<const u8>(wrapped, sizeof wrapped), out, sizeof out);

        check(length == 16, "RFC 3394 unwrap length");
        check(equals_hex(out, sizeof out, "00112233445566778899aabbccddeeff"),
              "RFC 3394 unwrap vector");

        u8 plain[16];
        u8 rewrapped[24];

        parse_hex("00112233445566778899aabbccddeeff", plain, sizeof plain);

        const usz wrapped_length = aes_wrap(kek, span<const u8>(plain, sizeof plain),
                                            rewrapped, sizeof rewrapped);

        check(wrapped_length == sizeof rewrapped, "RFC 3394 wrap length");
        check(equals_hex(rewrapped, sizeof rewrapped,
                         "1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5"),
              "RFC 3394 wrap vector");
    }

    void test_eapol() {
        u8 kck[eapol_mic_bytes];

        parse_hex("00112233445566778899aabbccddeeff", kck, sizeof kck);

        eapol_key key;

        key.key_info   = key_info_pairwise | key_info_mic | key_info_secure;
        key.key_length = 16;

        for (usz index = 0; index < 8; ++index) {
            key.replay[index] = static_cast<u8>(index + 1);
        }

        for (usz index = 0; index < eapol_nonce_bytes; ++index) {
            key.nonce[index] = static_cast<u8>(index);
        }

        const u8 data[] = {0xdd, 0x0e, 0x00, 0x0f, 0xac, 0x04};
        u8       frame[160];

        const usz length =
            build_eapol_key(key, span<const u8>(data, sizeof data), frame, sizeof frame);

        check(length == eapol_data_offset + sizeof data, "eapol frame length");

        eapol_mic(kck, frame, length);

        eapol_key parsed;

        check(parse_eapol_key(span<const u8>(frame, length), parsed),
              "eapol frame parses");
        check(parsed.key_info == key.key_info, "key info roundtrip");
        check(parsed.data.size() == sizeof data && parsed.data[5] == 0x04,
              "key data roundtrip");

        bool nonce_equal = true;

        for (usz index = 0; index < eapol_nonce_bytes; ++index) {
            if (parsed.nonce[index] != key.nonce[index])
                nonce_equal = false;
        }

        check(nonce_equal, "nonce roundtrip");

        u8 tampered[160];

        for (usz index = 0; index < length; ++index) {
            tampered[index] = frame[index];
        }

        tampered[20] ^= 0x80;

        eapol_mic(kck, tampered, length);

        bool differs = false;

        for (usz index = 0; index < eapol_mic_bytes; ++index) {
            if (tampered[eapol_mic_offset + index] != frame[eapol_mic_offset + index])
                differs = true;
        }

        check(differs, "mic depends on the frame");
    }

    void test_handshake() {
        u8 pmk[pmk_bytes];

        (void) derive_pmk(bytes("password", 8), bytes("IEEE", 4), pmk);

        u8 sta[6]   = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
        u8 bssid[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x02};
        u8 snonce[32];
        u8 anonce[32];

        for (usz index = 0; index < 32; ++index) {
            snonce[index] = static_cast<u8>(index);
            anonce[index] = static_cast<u8>(0xa0 + index);
        }

        handshake supplicant;

        supplicant.begin(pmk, span<const u8>(sta, 6), span<const u8>(bssid, 6), snonce);

        u8 ptk[ptk_bytes];

        (void) derive_ptk(pmk, span<const u8>(anonce, 32), span<const u8>(snonce, 32),
                          span<const u8>(bssid, 6), span<const u8>(sta, 6), ptk);

        // Message 1 from the AP: pairwise, ack, ANonce.
        eapol_key message1;

        message1.key_info   = 2 | key_info_pairwise | key_info_ack;
        message1.key_length = 16;
        message1.replay[0]  = 1;

        for (usz index = 0; index < 32; ++index) {
            message1.nonce[index] = anonce[index];
        }

        u8 frame[160];
        u8 reply[160];

        const usz frame_length =
            build_eapol_key(message1, span<const u8>(), frame, sizeof frame);
        const usz reply_length =
            supplicant.receive(span<const u8>(frame, frame_length), reply, sizeof reply);

        check(reply_length != 0, "message 2 is produced");
        check(supplicant.step() == handshake_step::message_2_ready, "state is message 2");

        eapol_key message2;

        check(parse_eapol_key(span<const u8>(reply, reply_length), message2),
              "message 2 parses");
        check((message2.key_info & key_info_mic) != 0 &&
                  (message2.key_info & key_info_ack) == 0,
              "message 2 has MIC and no ack");

        bool nonce_equal = true;

        for (usz index = 0; index < 32; ++index) {
            if (message2.nonce[index] != snonce[index])
                nonce_equal = false;
        }

        check(nonce_equal, "message 2 carries SNonce");

        u8 copy[160];

        for (usz index = 0; index < reply_length; ++index) {
            copy[index] = reply[index];
        }

        for (usz index = 0; index < eapol_mic_bytes; ++index) {
            copy[eapol_mic_offset + index] = 0;
        }

        u8 digest[sha1_bytes];

        hmac_sha1(span<const u8>(ptk + kck_offset, eapol_mic_bytes),
                  span<const u8>(copy, reply_length), digest);
        check(equals_hex(digest, eapol_mic_bytes, "00000000000000000000000000000000") ||
                  !equals_hex(reply + eapol_mic_offset, eapol_mic_bytes,
                              "00000000000000000000000000000000"),
              "message 2 MIC is set");

        // Message 3 from the AP with a plaintext GTK KDE.
        eapol_key message3;

        message3.key_info = 2 | key_info_pairwise | key_info_ack | key_info_mic |
                            key_info_install | key_info_secure;
        message3.replay[0] = 2;

        for (usz index = 0; index < 32; ++index) {
            message3.nonce[index] = anonce[index];
        }

        u8 key_data[24] = {0xdd, 0x16, 0x00, 0x0f, 0xac, 0x01, 0x01, 0x00};

        for (usz index = 0; index < 16; ++index) {
            key_data[8 + index] = static_cast<u8>(0x40 + index);
        }

        const usz message3_length = build_eapol_key(
            message3, span<const u8>(key_data, sizeof key_data), frame, sizeof frame);

        eapol_mic(ptk + kck_offset, frame, message3_length);

        const usz final_length = supplicant.receive(
            span<const u8>(frame, message3_length), reply, sizeof reply);

        check(final_length != 0, "message 4 is produced");
        check(supplicant.step() == handshake_step::complete, "handshake completes");
        check(supplicant.gtk().size() == 16, "GTK is extracted");
        check(supplicant.gtk()[0] == 0x40 && supplicant.gtk()[15] == 0x4f,
              "GTK bytes match");
    }
} // namespace

int main() {
    test_sha1();
    test_hmac();
    test_pmk();
    test_ptk();
    test_aes();
    test_unwrap();
    test_eapol();
    test_handshake();

    if (failures != 0) {
        std::printf("%d failure(s)\n", failures);

        return 1;
    }

    std::printf("wpa2: all checks passed\n");

    return 0;
}
