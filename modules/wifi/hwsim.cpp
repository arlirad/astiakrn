#include "hwsim.hpp"

#include <astia/api/wifi.h>
#include <astia/log.hpp>
#include <astia/net/netlink.hpp>

#include "aes.hpp"
#include "eapol.hpp"
#include "handshake.hpp"
#include "wpa2.hpp"

namespace astia::wifi {
    namespace {
        constexpr usz simulated_bss_count = 2;
        constexpr usz station_max         = 8;

        struct simulated_bss {
            const char* ssid;
            u16         channel;
            i16         signal;
            security    cipher;
        };

        constexpr simulated_bss simulated_bss_table[simulated_bss_count] = {
            {"astia", 1, -40, security::open},
            {"astia-secure", 6, -55, security::wpa2_psk},
        };

        usz text_length(const char* text) {
            if (text == nullptr)
                return 0;

            usz length = 0;

            while (text[length] != '\0') {
                ++length;
            }

            return length;
        }

        bool same_address(const u8* left, const u8* right) {
            for (usz index = 0; index < bssid_bytes; ++index) {
                if (left[index] != right[index])
                    return false;
            }

            return true;
        }

        bool text_equal(const char* left, const char* right) {
            if (left == nullptr || right == nullptr)
                return false;

            while (*left != '\0' && *left == *right) {
                ++left;
                ++right;
            }

            return *left == *right;
        }

        void simulation_addresses(u8 bssid[6], u8 sta[6]) {
            const u8 ap[6]  = {0x02, 0, 0, 0, 0, 0x02};
            const u8 own[6] = {0x02, 0, 0, 0, 0, 0x10};

            for (usz index = 0; index < 6; ++index) {
                bssid[index] = ap[index];
                sta[index]   = own[index];
            }
        }

        void emit_eapol(const u8* frame, usz length,
                        astia::u32 type    = ASTIA_NL_WIFI_EAPOL,
                        const u8*  address = nullptr) {
            astia_wifi_eapol message{};

            message.index  = 0;
            message.length = static_cast<u16>(length);

            if (address != nullptr) {
                for (usz index = 0; index < bssid_bytes; ++index) {
                    message.address[index] = address[index];
                }
            }

            for (usz index = 0; index < length && index < ASTIA_WIFI_EAPOL_MAX; ++index) {
                message.frame[index] = frame[index];
            }

            (void) astia::net::broadcast_netlink_event(type, &message);
        }

        class simulated final : public device {
            public:
            const char* name() const override {
                return "hwsim";
            }

            bool scan() override {
                scanned_ = true;

                return true;
            }

            usz scan_results(bss_info* out, usz capacity) override {
                if (!scanned_ || out == nullptr)
                    return 0;

                const usz count =
                    capacity < simulated_bss_count ? capacity : simulated_bss_count;

                for (usz index = 0; index < count; ++index) {
                    const simulated_bss& source = simulated_bss_table[index];

                    bss_info& info = out[index];

                    info          = {};
                    info.bssid[0] = 0x02;
                    info.bssid[5] = static_cast<u8>(index + 1);
                    info.channel  = source.channel;
                    info.signal   = source.signal;
                    info.cipher   = source.cipher;

                    const usz length = text_length(source.ssid);

                    info.ssid_length = static_cast<u8>(length);

                    for (usz byte = 0; byte < length && byte < ssid_max; ++byte) {
                        info.ssid[byte] = static_cast<u8>(source.ssid[byte]);
                    }
                }

                usz total = count;

                if (_ap_active && total < capacity) {
                    bss_info& info = out[total++];

                    info          = {};
                    info.bssid[0] = 0x02;
                    info.bssid[5] = 0x02;
                    info.channel  = _ap_channel;
                    info.signal   = -30;
                    info.cipher =
                        _ap_passphrase[0] != '\0' ? security::wpa2_psk : security::open;

                    const usz length = text_length(_ap_ssid);

                    info.ssid_length = static_cast<u8>(length);

                    for (usz byte = 0; byte < length && byte < ssid_max; ++byte) {
                        info.ssid[byte] = static_cast<u8>(_ap_ssid[byte]);
                    }
                }

                return total;
            }

            bool connect(const char* ssid, const char* passphrase) override {
                if (_ap_active && text_equal(ssid, _ap_ssid)) {
                    const bool keyed = _ap_passphrase[0] != '\0';

                    if (keyed && (passphrase == nullptr || passphrase[0] == '\0'))
                        return false;

                    if (keyed && !text_equal(passphrase, _ap_passphrase))
                        return false;

                    u8 bssid[6];
                    u8 sta[6];

                    simulation_addresses(bssid, sta);

                    // Each association gets its own station address so the
                    // station table can hold more than one.
                    sta[5] = static_cast<u8>(0x10 + _station_count);

                    const u8 aid = static_cast<u8>(_station_count + 1);

                    if (!add_station(sta, aid))
                        return false;

                    for (usz byte = 0; byte < bssid_bytes; ++byte) {
                        _current_station[byte] = sta[byte];
                    }

                    connected_ = true;

                    if (_relay) {
                        // Userspace owns the authenticator: announce the
                        // station and let wpad run the handshake.
                        astia_wifi_station_event event{};

                        event.index = 0;
                        event.aid   = aid;
                        event.flags = 1;

                        for (usz byte = 0; byte < bssid_bytes; ++byte) {
                            event.address[byte] = sta[byte];
                            event.bssid[byte]   = bssid[byte];
                        }

                        (void) astia::net::broadcast_netlink_event(ASTIA_NL_WIFI_STATION,
                                                                   &event);

                        return true;
                    }

                    if (keyed && !start_handshake(_ap_ssid, _ap_passphrase))
                        return false;

                    return true;
                }

                for (const simulated_bss& entry : simulated_bss_table) {
                    if (!text_equal(ssid, entry.ssid))
                        continue;

                    if (entry.cipher == security::wpa2_psk &&
                        (passphrase == nullptr || passphrase[0] == '\0'))
                        return false;

                    connected_ = true;

                    if (entry.cipher == security::wpa2_psk && passphrase != nullptr) {
                        if (!start_handshake(entry.ssid, passphrase))
                            return false;
                    }

                    return true;
                }

                return false;
            }

            bool disconnect() override {
                connected_ = false;

                return true;
            }

            bool connected() const override {
                return connected_;
            }

            bool set_key(u8 kind, const u8* key, usz length) override {
                if (key == nullptr || length == 0 || length > sizeof _group_key)
                    return false;

                u8* destination =
                    kind == ASTIA_WIFI_KEY_GROUP ? _group_key : _pairwise_key;

                for (usz index = 0; index < length; ++index)
                    destination[index] = key[index];

#if !defined(ASTIA_WIFI_HOST_TEST)
                astia::log::context<"hwsim">::info("key installed kind=%u len=%u",
                                                   static_cast<unsigned>(kind),
                                                   static_cast<unsigned>(length));
#endif

                return true;
            }

            bool eapol(const u8* frame, usz length) override {
                if (_relay && frame != nullptr) {
                    astia_wifi_ap_eapol message{};

                    message.index  = 0;
                    message.length = static_cast<u16>(length);

                    for (usz byte = 0; byte < bssid_bytes; ++byte) {
                        message.address[byte] = _current_station[byte];
                    }

                    for (usz byte = 0; byte < length && byte < ASTIA_WIFI_EAPOL_MAX;
                         ++byte) {
                        message.frame[byte] = frame[byte];
                    }

                    (void) astia::net::broadcast_netlink_event(ASTIA_NL_WIFI_AP_EAPOL,
                                                               &message);

                    return true;
                }

                if (frame == nullptr || _stage == 0)
                    return false;

                eapol_key key;

                if (!parse_eapol_key(span<const u8>(frame, length), key))
                    return false;

                const bool pairwise = (key.key_info & key_info_pairwise) != 0;
                const bool mic      = (key.key_info & key_info_mic) != 0;
                const bool ack      = (key.key_info & key_info_ack) != 0;

                if (!pairwise || !mic || ack)
                    return false;

                if (_stage == 1) {
                    for (usz index = 0; index < snonce_bytes; ++index) {
                        _snonce[index] = key.nonce[index];
                    }

                    u8 bssid[6];
                    u8 sta[6];

                    simulation_addresses(bssid, sta);

                    if (!derive_ptk(_pmk, span<const u8>(_anonce, sizeof _anonce),
                                    span<const u8>(_snonce, sizeof _snonce),
                                    span<const u8>(bssid, 6), span<const u8>(sta, 6),
                                    _ptk))
                        return false;

                    if (!mic_valid(frame, length))
                        return false;

                    _stage = 2;

                    return send_message_3();
                }

                if (_stage == 2) {
                    if (!mic_valid(frame, length))
                        return false;

                    _stage = 3;

                    return true;
                }

                return false;
            }

            bool start_ap(const char* ssid, const char* passphrase,
                          u16 channel) override {
                const usz length = text_length(ssid);
                const usz secret = text_length(passphrase);

                if (length == 0 || length >= sizeof _ap_ssid || channel == 0 ||
                    secret >= sizeof _ap_passphrase)
                    return false;

                for (usz index = 0; index < length; ++index) {
                    _ap_ssid[index] = ssid[index];
                }

                _ap_ssid[length] = '\0';

                for (usz index = 0; index < secret; ++index) {
                    _ap_passphrase[index] = passphrase[index];
                }

                _ap_passphrase[secret] = '\0';
                _ap_channel            = channel;
                _ap_active             = true;
                _relay                 = true;
                _station_count         = 0;

                return true;
            }

            bool stop_ap() override {
                _ap_active     = false;
                _station_count = 0;

                return true;
            }

            bool add_station(const u8* address, u8 aid) override {
                (void) aid;

                if (!_ap_active || address == nullptr || _station_count == station_max)
                    return false;

                for (usz index = 0; index < _station_count; ++index) {
                    if (same_address(_stations[index], address))
                        return false;
                }

                for (usz byte = 0; byte < bssid_bytes; ++byte) {
                    _stations[_station_count][byte] = address[byte];
                }

                ++_station_count;

                return true;
            }

            bool ap_eapol(const u8* address, const u8* frame, usz length) override {
                if (!_relay || address == nullptr || frame == nullptr)
                    return false;

                bool known = false;

                for (usz index = 0; index < _station_count; ++index)
                    known = known || same_address(_stations[index], address);

                if (!known)
                    return false;

                emit_eapol(frame, length, ASTIA_NL_WIFI_EAPOL, _current_station);

                return true;
            }

            bool remove_station(const u8* address) override {
                if (address == nullptr)
                    return false;

                for (usz index = 0; index < _station_count; ++index) {
                    if (!same_address(_stations[index], address))
                        continue;

                    for (usz byte = 0; byte < bssid_bytes; ++byte) {
                        _stations[index][byte] = _stations[_station_count - 1][byte];
                    }

                    --_station_count;

                    return true;
                }

                return false;
            }

            private:
            bool start_handshake(const char* ssid, const char* passphrase) {
                const span<const u8> ssid_bytes(reinterpret_cast<const u8*>(ssid),
                                                text_length(ssid));
                const span<const u8> passphrase_bytes(
                    reinterpret_cast<const u8*>(passphrase), text_length(passphrase));

                if (!derive_pmk(passphrase_bytes, ssid_bytes, _pmk))
                    return false;

                for (usz index = 0; index < 32; ++index) {
                    _anonce[index] = static_cast<u8>(0xa0 + index);
                    _gtk[index]    = static_cast<u8>(0x40 + index);
                }

                _stage = 1;

                return send_message_1();
            }

            bool send_message_1() {
                eapol_key message;

                message.key_info   = 2 | key_info_pairwise | key_info_ack;
                message.key_length = 16;
                message.replay[7]  = 1;

                for (usz index = 0; index < 32; ++index) {
                    message.nonce[index] = _anonce[index];
                }

                u8 frame[160];

                const usz length =
                    build_eapol_key(message, span<const u8>(), frame, sizeof frame);

                if (length == 0)
                    return false;

                emit_eapol(frame, length, ASTIA_NL_WIFI_EAPOL, _current_station);

                return true;
            }

            bool send_message_3() {
                u8 key_data[24] = {0xdd, 0x16, 0x00, 0x0f, 0xac, 0x01, 0x01, 0x00};

                for (usz index = 0; index < sizeof key_data - 8; ++index) {
                    key_data[8 + index] = _gtk[index];
                }

                u8        wrapped[32];
                const usz wrapped_length =
                    aes_wrap(_ptk + kek_offset, span<const u8>(key_data, sizeof key_data),
                             wrapped, sizeof wrapped);

                if (wrapped_length == 0)
                    return false;

                eapol_key message;

                message.key_info = 2 | key_info_pairwise | key_info_ack | key_info_mic |
                                   key_info_install | key_info_secure |
                                   key_info_encrypted;
                message.key_length = 16;
                message.replay[7]  = 2;

                for (usz index = 0; index < 32; ++index) {
                    message.nonce[index] = _anonce[index];
                }

                u8 frame[160];

                const usz length =
                    build_eapol_key(message, span<const u8>(wrapped, wrapped_length),
                                    frame, sizeof frame);

                if (length == 0)
                    return false;

                eapol_mic(_ptk + kck_offset, frame, length);
                emit_eapol(frame, length, ASTIA_NL_WIFI_EAPOL, _current_station);

                return true;
            }

            bool mic_valid(const u8* frame, usz length) {
                if (length > eapol_frame_max)
                    return false;

                u8 copy[eapol_frame_max];

                for (usz index = 0; index < length; ++index) {
                    copy[index] = frame[index];
                }

                for (usz index = 0; index < eapol_mic_bytes; ++index) {
                    copy[eapol_mic_offset + index] = 0;
                }

                u8 digest[sha1_bytes];

                hmac_sha1(span<const u8>(_ptk + kck_offset, eapol_mic_bytes),
                          span<const u8>(copy, length), digest);

                for (usz index = 0; index < eapol_mic_bytes; ++index) {
                    if (digest[index] != frame[eapol_mic_offset + index])
                        return false;
                }

                return true;
            }

            u8   _pmk[32]{};
            u8   _anonce[32]{};
            u8   _snonce[32]{};
            u8   _ptk[48]{};
            u8   _gtk[32]{};
            u8   _pairwise_key[32]{};
            u8   _group_key[32]{};
            u8   _stage     = 0;
            bool connected_ = false;
            bool scanned_   = false;
            char _ap_ssid[ssid_max + 1]{};
            char _ap_passphrase[65]{};
            u16  _ap_channel = 0;
            bool _ap_active  = false;
            bool _relay      = false;
            u8   _current_station[bssid_bytes]{};
            u8   _stations[station_max][bssid_bytes]{};
            usz  _station_count = 0;
        };

        constinit simulated simulated_instance;
    } // namespace

    device& simulated_device() {
        return simulated_instance;
    }
} // namespace astia::wifi
