#pragma once

#include <astia/core/spinlock.hpp>
#include <astia/fs/file.hpp>
#include <astia/fs/socket.hpp>

#include "raw_table.hpp"

namespace astia::ip {
    /// One AF_INET/SOCK_RAW endpoint.  It receives a copy of every accepted
    /// IPv4 datagram whose protocol matches (protocol 0 receives all of
    /// them) with the IP header included, and sends caller-built or
    /// kernel-encapsulated IPv4 datagrams.
    ///
    /// Receive is non-blocking, like the netlink socket: poll() says when a
    /// datagram is queued and recvfrom() drains it.
    class raw_socket final : public fs::dgram_sock,
                             public fs::pollable,
                             public raw_endpoint {
        public:
        static constexpr u32 queue_depth = 4;

        explicit raw_socket(u32 protocol);
        ~raw_socket() override;

        bool matches(u8 protocol) const override {
            return _protocol == 0 || _protocol == protocol;
        }

        void enqueue(const ipv4_header& header, const net::packet_view& payload) override;

        /// True when the endpoint table accepted this socket.
        bool registered() const {
            return _registered;
        }

        fs::file_mode mode() const override;

        long setsockopt(u32 level, u32 name, span<const u8> value) override;
        long getsockopt(u32 level, u32 name, span<u8> value, u32& length) override;
        u16  family() const override;
        u32  socket_type() const override;
        long local_address(astia_sockaddr& out) const override;
        long peer_address(astia_sockaddr& out) const override;

        long            bind(const astia_sockaddr& address,
                             const char*           canonical = nullptr) override;
        long            connect(const astia_sockaddr& address,
                                const char*           canonical = nullptr) override;
        core::task<i64> sendto(span<const u8> data, const astia_sockaddr& destination,
                               core::cltoken token = {}, bool nonblock = false) override;
        core::task<fs::message> recvfrom(span<u8>      data,
                                         core::cltoken token = {}) override;
        core::task<i64> sendmsg(span<const u8> data, const astia_sockaddr* destination,
                                const mm::shptr<fs::unix_control>& control,
                                const fs::ip_pktinfo& ip, core::cltoken token = {},
                                bool nonblock = false) override;
        core::task<fs::message> recvmsg(span<u8> data, core::cltoken token = {}) override;

        optional<fs::pollable&> as_pollable() override;
        u32                     poll(u32 events, u32 flags) override;

        private:
        core::task<i64> send_datagram(span<const u8>        data,
                                      const astia_sockaddr& destination,
                                      core::cltoken token, bool nonblock,
                                      const fs::ip_pktinfo* ip);

        private:
        struct datagram {
            u32 length = 0;
            u8  data[net::datagram_capacity]{};
        };

        u32            _protocol   = 0;
        bool           _registered = false;
        bool           _hdrincl    = false;
        u8             _ttl        = 64;
        bool           _bound      = false;
        net::address   _local{};
        bool           _connected = false;
        net::address   _peer{};
        core::spinlock _lock;
        datagram       _queue[queue_depth]{};
        u32            _head  = 0;
        u32            _count = 0;
    };

    /// Creates a raw socket for `protocol`; empty when the table is full.
    mm::shptr<fs::file> make_raw_socket(u32 protocol);
} // namespace astia::ip
