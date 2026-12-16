#pragma once

#include <astia/net/protocol.hpp>

#include "../headers/ipv4.hpp"

namespace astia::ip {
    /// A consumer of raw IPv4 datagrams: every accepted datagram is copied to
    /// each endpoint whose #matches() says yes.  The table keeps no
    /// ownership; an endpoint unregisters itself before it is destroyed.
    class raw_endpoint {
        public:
        virtual ~raw_endpoint() = default;

        /// True for the IP protocol numbers this endpoint wants (0 = all).
        virtual bool matches(u8 protocol) const = 0;

        /// Copies one datagram, IP header included.  Runs with the table
        /// locked, so it must not block or re-enter the table.
        virtual void enqueue(const ipv4_header&      header,
                             const net::packet_view& payload) = 0;
    };

    /// Adds/removes an endpoint; registration fails when the table is full.
    bool register_raw_endpoint(raw_endpoint& value);
    void unregister_raw_endpoint(raw_endpoint& value);

    /// Copies an accepted IPv4 datagram to every matching endpoint.
    void raw_deliver(const ipv4_header& header, const net::packet_view& payload);
} // namespace astia::ip
