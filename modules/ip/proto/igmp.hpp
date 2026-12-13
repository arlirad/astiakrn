#pragma once

#include <astia/net/multicast.hpp>
#include <astia/net/protocol.hpp>

#include "../headers/igmp.hpp"
#include "../types/address.hpp"

namespace astia::ip {
    /// Registered as `net::protocol_id::igmp`: answers membership queries for
    /// the groups the host joined and emits the reports and leaves the
    /// multicast registry asks for.  A pragmatic IGMPv2 subset - reports are
    /// sent immediately, without the random-delay suppression a busy LAN
    /// would need.
    class igmp_protocol final : public net::protocol {
        public:
        net::protocol_id id() const override;

        void receive(const net::protocol_packet& packet) override;

        /// Registry hook: report a first join, leave a last membership.
        void membership_changed(const net::multicast_change& value);

        private:
        /// Send one IGMP message for `group` from the link's IPv4 address,
        /// addressed to `destination` with TTL 1.
        void transmit(net::link& egress, igmp_type type, ipv4_address group,
                      ipv4_address destination, u8 max_response = 0);
    };
} // namespace astia::ip
