#include "netlink.hpp"

#include <astia/api/ppp.h>
#include <astia/net/netlink.hpp>

#include "session.hpp"

namespace astia::ppp {
    namespace {
        i32 mutate_up(span<const u8> body) {
            if (body.size() < sizeof(astia_ppp_up))
                return -EINVAL;

            astia_ppp_up request{};

            __builtin_memcpy(&request, body.data(), sizeof request);

            return static_cast<i32>(session::instance().start(request));
        }

        i32 mutate_down(span<const u8> body) {
            if (body.size() < sizeof(astia_ppp_down))
                return -EINVAL;

            astia_ppp_down request{};

            __builtin_memcpy(&request, body.data(), sizeof request);

            return static_cast<i32>(session::instance().stop(request));
        }

        i32 fill_status(usz index, span<u8> payload) {
            return session::instance().status(index, payload);
        }

        usz serialize_event(const void* value, span<u8> payload) {
            if (value == nullptr || payload.size() < sizeof(astia_ppp_status))
                return 0;

            __builtin_memcpy(payload.data(), value, sizeof(astia_ppp_status));

            return sizeof(astia_ppp_status);
        }

        struct start_request : astia::net::handler<start_request, ASTIA_NL_PPP_UP,
                                                   astia::net::message_kind::request> {
            static i32 mutate(span<const u8> body) {
                return mutate_up(body);
            }
        };

        struct stop_request : astia::net::handler<stop_request, ASTIA_NL_PPP_DOWN,
                                                  astia::net::message_kind::request> {
            static i32 mutate(span<const u8> body) {
                return mutate_down(body);
            }
        };

        struct status_dump : astia::net::handler<status_dump, ASTIA_NL_PPP_GET,
                                                 astia::net::message_kind::dump> {
            static i32 fill(usz index, span<const u8> request, span<u8> payload) {
                (void) request;

                return fill_status(index, payload);
            }
        };

        struct state_event : astia::net::handler<state_event, ASTIA_NL_PPP_EVENT,
                                                 astia::net::message_kind::event,
                                                 ASTIA_PPP_EVENT_GROUP> {
            static usz event(const void* value, span<u8> payload) {
                return serialize_event(value, payload);
            }
        };

        bool registered = false;
    } // namespace

    bool netlink_init() {
        if (registered)
            return true;

        const astia::net::netlink_descriptor* const descriptors[] = {
            &start_request::descriptor,
            &stop_request::descriptor,
            &status_dump::descriptor,
            &state_event::descriptor,
        };

        for (const astia::net::netlink_descriptor* descriptor : descriptors) {
            if (!astia::net::register_netlink_handler(*descriptor))
                return false;
        }

        registered = true;

        return true;
    }

    void netlink_shutdown() {
        if (!registered)
            return;

        const u16 types[] = {ASTIA_NL_PPP_UP, ASTIA_NL_PPP_DOWN, ASTIA_NL_PPP_GET,
                             ASTIA_NL_PPP_EVENT};

        for (const u16 type : types) {
            astia::net::unregister_netlink_handler(type);
        }

        registered = false;
    }
} // namespace astia::ppp
