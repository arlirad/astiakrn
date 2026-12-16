#pragma once

#include <astia/net/protocol.hpp>

#include "reassembly.hpp"

namespace astia::ip {
    /// Registered as `net::protocol_id::ipv4`: parses and validates ingress
    /// datagrams, reassembles fragments, dispatches the next header, and
    /// encapsulates egress payloads into an IPv4 header (fragmenting them to
    /// the egress MTU when the datagram allows it).
    class ipv4_protocol final : public net::protocol {
        public:
        net::protocol_id id() const override;

        void receive(const net::protocol_packet& packet) override;

        core::task<void> send(const net::protocol_tx& request) override;

        private:
        /// Destination checks shared by whole and reassembled datagrams,
        /// then dispatch to the next-header protocol.  `header` is the
        /// received one, or the reassembled datagram's reconstructed header.
        void deliver(const net::protocol_packet& packet, const ipv4_header& header,
                     const net::packet_view& payload);

        reassembly_table _reassembly;
    };
} // namespace astia::ip
