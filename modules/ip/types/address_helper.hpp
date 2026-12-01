#pragma once

#include <astia/net/address_helper.hpp>

#include "address.hpp"

namespace astia::ip {
    /// IPv4 policy for the generic kernel: 4-byte addresses, IPv4 as the
    /// egress protocol, all-ones limited broadcast, all-zero wildcard.
    class inet_address_helper final : public net::address_helper {
        public:
        net::address_family family() const override {
            return net::address_family::inet;
        }

        net::protocol_id protocol() const override {
            return net::protocol_id::ipv4;
        }

        u8 width() const override {
            return static_cast<u8>(ipv4_address::size);
        }

        bool is_limited_broadcast(const net::address& value) const override;

        bool is_unspecified(const net::address& value) const override;

        net::address wildcard() const override;
    };
} // namespace astia::ip
