#pragma once

#include <astia/core/spinlock.hpp>
#include <astia/net/protocol.hpp>

#include "../headers/udp.hpp"
#include "../udp_socket.hpp"

namespace astia::udp {
    /// Registered as `net::protocol_id::udp`.
    ///
    /// The protocol validates the wire header (length and checksum), owns
    /// the bound-port table and dispatches each datagram to the socket that
    /// owns the destination port.  Sockets are fixed slots: the RX path
    /// never allocates a socket, only the datagram copy.
    class udp_protocol final : public net::protocol {
        public:
        static constexpr u16 max_sockets     = 32;
        static constexpr u16 ephemeral_first = 49152;
        static constexpr u16 ephemeral_last  = 65535;

        net::protocol_id id() const override;

        void receive(const net::protocol_packet& packet) override;

        /// Allocate a socket slot, or nullptr when the table is full.
        socket* create();

        /// Release a socket's port and queued datagrams.
        void destroy(socket* value);

        private:
        friend class socket;

        /// Reserve `requested` (0 picks an ephemeral port).  With `reuse`
        /// a port already shared by reuse bindings is joined; returns false
        /// when the port is taken without sharing or the ephemeral range is
        /// full.
        bool reserve_port(u16 requested, bool reuse, u16& assigned);

        /// Drop one user of `port`; the port frees with its last one.
        /// The caller holds _lock.
        void release_port_locked(u16 port);

        void dispatch(const net::protocol_packet& packet, const udp_header& header);

        core::spinlock _lock{};
        socket         _sockets[max_sockets]{};
        bool           _used[max_sockets]{};

        /// One entry per bound port.  A port is shared only when every
        /// binding on it asked for reuse (SO_REUSEADDR/SO_REUSEPORT).
        struct port_binding {
            bool used  = false;
            bool reuse = false;
            u16  port  = 0;
            u16  users = 0;
        };

        port_binding _ports[max_sockets]{};
        u16          _next_ephemeral = ephemeral_first;
    };
} // namespace astia::udp
