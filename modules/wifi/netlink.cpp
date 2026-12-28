#include "netlink.hpp"

#include <astia/api/errno.h>
#include <astia/api/wifi.h>
#include <astia/log.hpp>
#include <astia/net/netlink.hpp>

#include "wifi.hpp"

namespace astia::wifi {
    namespace {
        // The wire structs are fixed width; the core only ever hands a bounded
        // payload to the filler.
        static_assert(sizeof(astia_wifi_device) <= astia::net::netlink_payload_max);
        static_assert(sizeof(astia_wifi_bss) <= astia::net::netlink_payload_max);
        static_assert(sizeof(astia_wifi_eapol) <= astia::net::netlink_payload_max);

        void copy_text(const char* source, char* destination, usz capacity, u8& length) {
            length = 0;

            if (source == nullptr)
                return;

            while (static_cast<usz>(length) + 1 < capacity && source[length] != '\0') {
                destination[length] = source[length];

                ++length;
            }
        }

        bool read_text(const char* source, u8 length, char* destination, usz capacity) {
            if (source == nullptr || length == 0 || length >= capacity)
                return false;

            for (u8 index = 0; index < length; ++index) {
                destination[index] = source[index];
            }

            destination[length] = '\0';

            return true;
        }

        i32 fill_device(usz index, span<u8> payload) {
            device* entry = device_at(index);
            if (entry == nullptr)
                return 0;

            astia_wifi_device row{};

            row.index     = static_cast<u32>(index);
            row.connected = entry->connected() ? 1 : 0;

            copy_text(entry->name(), row.name, sizeof row.name, row.name_length);

            if (payload.size() < sizeof row)
                return 0;

            __builtin_memcpy(payload.data(), &row, sizeof row);

            return static_cast<i32>(sizeof row);
        }

        i32 fill_bss(usz index, span<const u8> request, span<u8> payload) {
            // Optional request body (astia_wifi_interface) selects the
            // interface; an empty body keeps the old device-0 default.
            astia_wifi_interface selector{};

            if (!request.empty()) {
                if (request.size() < sizeof selector)
                    return 0;

                __builtin_memcpy(&selector, request.data(), sizeof selector);
            }

            device* entry = device_at(selector.index);
            if (entry == nullptr)
                return 0;

            bss_info table[bss_max];

            const usz count = entry->scan_results(table, bss_max);

            if (index >= count)
                return 0;

            const bss_info& source = table[index];

            astia_wifi_bss row{};

            for (usz byte = 0; byte < bssid_bytes; ++byte) {
                row.bssid[byte] = source.bssid[byte];
            }

            for (usz byte = 0; byte < source.ssid_length; ++byte) {
                row.ssid[byte] = source.ssid[byte];
            }

            row.ssid_length = source.ssid_length;
            row.cipher      = static_cast<u8>(source.cipher);
            row.channel     = source.channel;
            row.signal      = source.signal;

            if (payload.size() < sizeof row)
                return 0;

            __builtin_memcpy(payload.data(), &row, sizeof row);

            return static_cast<i32>(sizeof row);
        }

        i32 read_interface(span<const u8> body, astia_wifi_interface& request) {
            if (body.size() < sizeof request)
                return -EINVAL;

            __builtin_memcpy(&request, body.data(), sizeof request);

            return 0;
        }

        i32 mutate_scan(span<const u8> body) {
            astia_wifi_interface request{};

            const i32 read = read_interface(body, request);
            if (read < 0)
                return read;

            device* entry = device_at(request.index);
            if (entry == nullptr)
                return -ENODEV;

            return entry->scan() ? 0 : -EIO;
        }

        i32 mutate_disconnect(span<const u8> body) {
            astia_wifi_interface request{};

            const i32 read = read_interface(body, request);
            if (read < 0)
                return read;

            device* entry = device_at(request.index);
            if (entry == nullptr)
                return -ENODEV;

            return entry->disconnect() ? 0 : -EIO;
        }

        i32 mutate_connect(span<const u8> body) {
            if (body.size() < sizeof(astia_wifi_connect))
                return -EINVAL;

            astia_wifi_connect request{};

            __builtin_memcpy(&request, body.data(), sizeof request);

            char ssid[ASTIA_WIFI_SSID_MAX + 1];
            char passphrase[ASTIA_WIFI_PASSPHRASE_MAX + 1];

            if (!read_text(request.ssid, request.ssid_length, ssid, sizeof ssid) ||
                (request.passphrase_length != 0 &&
                 !read_text(request.passphrase, request.passphrase_length, passphrase,
                            sizeof passphrase)))
                return -EINVAL;

            device* entry = device_at(request.index);
            if (entry == nullptr)
                return -ENODEV;

            const char* secret = request.passphrase_length != 0 ? passphrase : nullptr;

            return entry->connect(ssid, secret) ? 0 : -EACCES;
        }

        i32 mutate_ap_eapol_send(span<const u8> body) {
            if (body.size() < sizeof(astia_wifi_ap_eapol))
                return -EINVAL;

            astia_wifi_ap_eapol frame{};

            __builtin_memcpy(&frame, body.data(), sizeof frame);

            if (frame.length > ASTIA_WIFI_EAPOL_MAX)
                return -EINVAL;

            device* entry = device_at(frame.index);
            if (entry == nullptr)
                return -ENODEV;

            return entry->ap_eapol(frame.address, frame.frame, frame.length) ? 0 : -EIO;
        }

        i32 mutate_start_ap(span<const u8> body) {
            if (body.size() < sizeof(astia_wifi_ap))
                return -EINVAL;

            astia_wifi_ap request{};

            __builtin_memcpy(&request, body.data(), sizeof request);

            if (request.ssid_length == 0 || request.ssid_length > ASTIA_WIFI_SSID_MAX ||
                request.passphrase_length > ASTIA_WIFI_PASSPHRASE_MAX)
                return -EINVAL;

            char ssid[ASTIA_WIFI_SSID_MAX + 1]{};
            char passphrase[ASTIA_WIFI_PASSPHRASE_MAX + 1]{};

            if (!read_text(request.ssid, request.ssid_length, ssid, sizeof ssid))
                return -EINVAL;

            if (request.passphrase_length != 0 &&
                !read_text(request.passphrase, request.passphrase_length, passphrase,
                           sizeof passphrase))
                return -EINVAL;

            device* entry = device_at(request.index);
            if (entry == nullptr)
                return -ENODEV;

            const char* secret = request.passphrase_length != 0 ? passphrase : nullptr;

            return entry->start_ap(ssid, secret, request.channel) ? 0 : -EACCES;
        }

        i32 mutate_stop_ap(span<const u8> body) {
            if (body.size() < sizeof(astia_wifi_interface))
                return -EINVAL;

            astia_wifi_interface request{};

            __builtin_memcpy(&request, body.data(), sizeof request);

            device* entry = device_at(request.index);
            if (entry == nullptr)
                return -ENODEV;

            return entry->stop_ap() ? 0 : -EACCES;
        }

        i32 mutate_station(span<const u8> body, bool add) {
            if (body.size() < sizeof(astia_wifi_station))
                return -EINVAL;

            astia_wifi_station request{};

            __builtin_memcpy(&request, body.data(), sizeof request);

            device* entry = device_at(request.index);
            if (entry == nullptr)
                return -ENODEV;

            if (add)
                return entry->add_station(request.address, request.aid) ? 0 : -EACCES;

            return entry->remove_station(request.address) ? 0 : -EACCES;
        }

        struct device_list : astia::net::handler<device_list, ASTIA_NL_WIFI_GET_DEVICES,
                                                 astia::net::message_kind::dump> {
            static i32 fill(usz index, span<u8> payload) {
                return fill_device(index, payload);
            }
        };

        struct scan_results : astia::net::handler<scan_results, ASTIA_NL_WIFI_GET_SCAN,
                                                  astia::net::message_kind::dump> {
            static i32 fill(usz index, span<const u8> request, span<u8> payload) {
                return fill_bss(index, request, payload);
            }
        };

        struct scan_request : astia::net::handler<scan_request, ASTIA_NL_WIFI_SCAN,
                                                  astia::net::message_kind::request> {
            static i32 mutate(span<const u8> body) {
                return mutate_scan(body);
            }
        };

        struct connect_request
            : astia::net::handler<connect_request, ASTIA_NL_WIFI_CONNECT,
                                  astia::net::message_kind::request> {
            static i32 mutate(span<const u8> body) {
                return mutate_connect(body);
            }
        };

        struct disconnect_request
            : astia::net::handler<disconnect_request, ASTIA_NL_WIFI_DISCONNECT,
                                  astia::net::message_kind::request> {
            static i32 mutate(span<const u8> body) {
                return mutate_disconnect(body);
            }
        };

        struct eapol_event : astia::net::handler<eapol_event, ASTIA_NL_WIFI_EAPOL,
                                                 astia::net::message_kind::event,
                                                 ASTIA_WIFI_EAPOL_GROUP> {
            static usz event(const void* value, span<u8> payload) {
                if (value == nullptr)
                    return 0;

                const astia_wifi_eapol& frame =
                    *static_cast<const astia_wifi_eapol*>(value);

                if (payload.size() < sizeof frame)
                    return 0;

                __builtin_memcpy(payload.data(), &frame, sizeof frame);

                return sizeof frame;
            }
        };

        struct set_key_request
            : astia::net::handler<set_key_request, ASTIA_NL_WIFI_SET_KEY,
                                  astia::net::message_kind::request> {
            static i32 mutate(span<const u8> body) {
                if (body.size() < sizeof(astia_wifi_key))
                    return -EINVAL;

                astia_wifi_key request{};

                __builtin_memcpy(&request, body.data(), sizeof request);

                if (request.length > ASTIA_WIFI_KEY_MAX)
                    return -EINVAL;

                device* entry = device_at(request.index);
                if (entry == nullptr)
                    return -ENODEV;

                return entry->set_key(request.kind, request.key, request.length) ? 0
                                                                                 : -EIO;
            }
        };

        struct eapol_send : astia::net::handler<eapol_send, ASTIA_NL_WIFI_EAPOL_SEND,
                                                astia::net::message_kind::request> {
            static i32 mutate(span<const u8> body) {
                if (body.size() < sizeof(astia_wifi_eapol))
                    return -EINVAL;

                astia_wifi_eapol frame{};

                __builtin_memcpy(&frame, body.data(), sizeof frame);

                if (frame.length > ASTIA_WIFI_EAPOL_MAX)
                    return -EINVAL;

                device* entry = device_at(frame.index);
                if (entry == nullptr)
                    return -ENODEV;

                return entry->eapol(frame.frame, frame.length) ? 0 : -EIO;
            }
        };

        struct station_event : astia::net::handler<station_event, ASTIA_NL_WIFI_STATION,
                                                   astia::net::message_kind::event,
                                                   ASTIA_WIFI_STATION_GROUP> {
            static usz event(const void* value, span<u8> payload) {
                if (value == nullptr || payload.size() < sizeof(astia_wifi_station_event))
                    return 0;

                __builtin_memcpy(payload.data(), value, sizeof(astia_wifi_station_event));

                return sizeof(astia_wifi_station_event);
            }
        };

        struct ap_eapol_event
            : astia::net::handler<ap_eapol_event, ASTIA_NL_WIFI_AP_EAPOL,
                                  astia::net::message_kind::event,
                                  ASTIA_WIFI_EAPOL_GROUP> {
            static usz event(const void* value, span<u8> payload) {
                if (value == nullptr || payload.size() < sizeof(astia_wifi_ap_eapol))
                    return 0;

                __builtin_memcpy(payload.data(), value, sizeof(astia_wifi_ap_eapol));

                return sizeof(astia_wifi_ap_eapol);
            }
        };

        struct ap_eapol_send
            : astia::net::handler<ap_eapol_send, ASTIA_NL_WIFI_AP_EAPOL_SEND,
                                  astia::net::message_kind::request> {
            static i32 mutate(span<const u8> body) {
                return mutate_ap_eapol_send(body);
            }
        };

        struct start_ap_request
            : astia::net::handler<start_ap_request, ASTIA_NL_WIFI_START_AP,
                                  astia::net::message_kind::request> {
            static i32 mutate(span<const u8> body) {
                return mutate_start_ap(body);
            }
        };

        struct stop_ap_request
            : astia::net::handler<stop_ap_request, ASTIA_NL_WIFI_STOP_AP,
                                  astia::net::message_kind::request> {
            static i32 mutate(span<const u8> body) {
                return mutate_stop_ap(body);
            }
        };

        struct add_station_request
            : astia::net::handler<add_station_request, ASTIA_NL_WIFI_ADD_STATION,
                                  astia::net::message_kind::request> {
            static i32 mutate(span<const u8> body) {
                return mutate_station(body, true);
            }
        };

        struct remove_station_request
            : astia::net::handler<remove_station_request, ASTIA_NL_WIFI_REMOVE_STATION,
                                  astia::net::message_kind::request> {
            static i32 mutate(span<const u8> body) {
                return mutate_station(body, false);
            }
        };
    } // namespace

    bool netlink_init() {
        const astia::net::netlink_descriptor* const descriptors[] = {
            &device_list::descriptor,         &scan_results::descriptor,
            &scan_request::descriptor,        &connect_request::descriptor,
            &disconnect_request::descriptor,  &eapol_event::descriptor,
            &eapol_send::descriptor,          &set_key_request::descriptor,
            &start_ap_request::descriptor,    &stop_ap_request::descriptor,
            &add_station_request::descriptor, &remove_station_request::descriptor,
            &station_event::descriptor,       &ap_eapol_event::descriptor,
            &ap_eapol_send::descriptor,
        };

        for (const astia::net::netlink_descriptor* descriptor : descriptors) {
            if (!astia::net::register_netlink_handler(*descriptor)) {
                astia::log::context<"wifi">::error("netlink type %u rejected",
                                                   static_cast<unsigned>(descriptor->id));

                return false;
            }
        }

        return true;
    }
} // namespace astia::wifi
