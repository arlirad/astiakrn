#include "address_helper.hpp"

namespace astia::ip {
    namespace {
        bool all_bytes(const net::address& value, u8 expected) {
            if (value.length != ipv4_address::size)
                return false;

            for (u8 i = 0; i < value.length; ++i) {
                if (value.bytes[i] != expected)
                    return false;
            }

            return true;
        }
    } // namespace

    bool inet_address_helper::is_limited_broadcast(const net::address& value) const {
        return value.family == net::address_family::inet && all_bytes(value, 0xff);
    }

    bool inet_address_helper::is_unspecified(const net::address& value) const {
        return value.family == net::address_family::inet && all_bytes(value, 0x00);
    }

    net::address inet_address_helper::wildcard() const {
        static constexpr u8 zero[ipv4_address::size] = {};

        return net::address::from_address(net::address_family::inet, zero, sizeof zero);
    }
} // namespace astia::ip
