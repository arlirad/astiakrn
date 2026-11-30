#pragma once

#include <astia/net/address_helper.hpp>

namespace astia_test {
    /// Host tests link the routing and UDP transports without loading ip.km,
    /// so they publish the same IPv4 rules the module would.
    class host_inet_address_helper final : public astia::net::address_helper {
        public:
        astia::net::address_family family() const override {
            return astia::net::address_family::inet;
        }

        astia::net::protocol_id protocol() const override {
            return astia::net::protocol_id::ipv4;
        }

        astia::u8 width() const override {
            return 4;
        }

        bool is_limited_broadcast(const astia::net::address& value) const override {
            return value.family == astia::net::address_family::inet && all(value, 0xff);
        }

        bool is_unspecified(const astia::net::address& value) const override {
            return value.family == astia::net::address_family::inet && all(value, 0x00);
        }

        astia::net::address wildcard() const override {
            static constexpr astia::u8 zero[4] = {};

            return astia::net::address::from_address(astia::net::address_family::inet,
                                                     zero, sizeof zero);
        }

        private:
        static bool all(const astia::net::address& value, astia::u8 expected) {
            if (value.length != 4)
                return false;

            for (astia::u8 i = 0; i < value.length; ++i) {
                if (value.bytes[i] != expected)
                    return false;
            }

            return true;
        }
    };

    inline void register_ipv4_address_helper() {
        static host_inet_address_helper helper;

        (void) astia::net::register_address_helper(helper);
    }

    /// Include-for-effect: transport-only host tests get the rules without a
    /// setup call in every file.
    [[maybe_unused]] inline const bool ipv4_address_helper_registered =
        (register_ipv4_address_helper(), true);
} // namespace astia_test
