#pragma once

#include <astia/net/protocol.hpp>
#include <astia/span.hpp>

#include "../headers/icmp.hpp"
#include "../headers/ipv4.hpp"
#include "../types/address.hpp"

namespace astia::ip {
    /// Builds the ICMP reply message for a validated echo request.  `message`
    /// receives the 8-byte echo header plus the request payload and is fully
    /// encapsulated later by the IPv4 layer.  Returns the message length, or
    /// 0 when `request` is not a well-formed echo request or does not fit.
    usz build_echo_reply(const net::packet_view& request, span<u8> message);

    /// Sends an ICMP error for `original` back to its source: destination
    /// unreachable or time exceeded.  `parameter` fills the unused header
    /// field (the next-hop MTU for code 4).  Stays silent when RFC 1122
    /// forbids an answer: a non-unicast source or destination, the
    /// unspecified source, or an ICMP error as the original message.
    void send_icmp_error(net::link& egress, const net::address& link_destination,
                         const ipv4_header&      original,
                         const net::packet_view& original_payload, icmp_type type,
                         u8 code, u32 parameter = 0);

    /// Registered as `net::protocol_id::icmp`: answers echo requests.
    class icmp_protocol final : public net::protocol {
        public:
        net::protocol_id id() const override;

        void receive(const net::protocol_packet& packet) override;
    };
} // namespace astia::ip
