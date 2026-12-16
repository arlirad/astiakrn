#pragma once

#include <astia/core/cancellation.hpp>
#include <astia/core/completion.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>
#include <astia/core/wait_queue.hpp>
#include <astia/net/address.hpp>
#include <astia/net/builder.hpp>
#include <astia/net/link.hpp>
#include <astia/net/port.hpp>
#include <astia/span.hpp>

namespace astia::udp {
    class udp_protocol;

    /// A UDP endpoint address.  An invalid `host` means "any local address"
    /// for bind, matching the IPv4 wildcard bind.
    struct endpoint {
        net::address host{};
        net::port    port{};

        bool valid() const {
            return port.value() != 0 && host.family == net::address_family::inet &&
                   host.length == 4;
        }
    };

    /// Everything the IP layer needs to transmit one datagram.  Routing and
    /// neighbour resolution stay outside UDP; the caller passes the resolved
    /// egress link and next-hop link address.
    struct route {
        net::link_ref egress{};
        net::address  link_destination{};
        net::address  source{};
        net::address  destination{};
        core::cltoken token{};
        /// Per-datagram IP parameters from the socket options.
        u8 ttl = 64;
        u8 tos = 0;
    };

    /// One receive.  `length` is the number of payload bytes copied into the
    /// caller's buffer (or a negative errno); `datagram_length` is the full
    /// datagram size, so a short buffer can report that it truncated.
    /// `destination` is the IPv4 address the datagram was addressed to and
    /// `ifindex` the one-based interface it arrived on (0 when unknown).
    struct receive_result {
        i64          length          = 0;
        u32          datagram_length = 0;
        net::address destination{};
        net::address spec_dst{};
        u32          ifindex = 0;
    };

    /// One UDP socket.  Every operation that can wait on the network is a
    /// coroutine: bind/connect complete synchronously, send awaits the IPv4
    /// transmit path, and receive parks on a one-shot completion until RX
    /// queues a datagram (or the waiter list is cancelled).
    ///
    /// RX runs in network context: `deliver()` only allocates/queues and
    /// hands waiters to the scheduler; it never resumes a consumer inline
    /// while holding the socket lock.
    class socket final {
        public:
        static constexpr u32 queue_limit      = 32;
        static constexpr u32 queue_byte_limit = 64_kib;

        socket() = default;
        ~socket();

        socket(const socket&)            = delete;
        socket& operator=(const socket&) = delete;

        /// Bind to `local` (port 0 picks an ephemeral port).  The IPv4 host
        /// must be empty (wildcard) or a four-byte INET address.
        core::task<i64> bind(endpoint local);

        /// Record the default peer and start filtering received datagrams.
        /// A socket with no local port is auto-bound to an ephemeral port.
        core::task<i64> connect(endpoint remote);

        /// Send one datagram.  `builder` owns the storage: this prepends the
        /// UDP header in front of the payload already placed in it.  Returns
        /// the payload length or a negative errno.
        core::task<i64> send(net::packet_builder& builder, span<const u8> payload,
                             endpoint destination, route path);

        /// Await one datagram.  A short buffer truncates the copy: `length`
        /// reports the bytes copied and `datagram_length` the full size of
        /// the datagram.  The datagram is consumed either way.
        core::task<receive_result> receive(span<u8> buffer, endpoint& source,
                                           core::cltoken token = {}, u64 timeout_ns = 0);

        /// Non-blocking variant used by polling consumers and tests.
        receive_result try_receive(span<u8> buffer, endpoint& source);

        bool readable() const;

        /// Kernel wake-up installed by the fs adapter, so poll()/select()
        /// see a datagram without the module depending on kernel internals.
        void set_ready_notifier(void (*fn)(void*), void* context) {
            _ready_notifier = fn;
            _ready_context  = context;
        }

        const endpoint& local() const {
            return _local;
        }

        const endpoint& peer() const {
            return _peer;
        }

        bool connected() const {
            return _connected;
        }

        /// Set before bind(): share the port with other reuse bindings.
        void set_reuse(bool value) {
            _reuse = value;
        }

        private:
        friend class udp_protocol;

        void (*_ready_notifier)(void*) = nullptr;
        void* _ready_context           = nullptr;

        struct datagram final {
            datagram*    next = nullptr;
            net::address source_host{};
            net::port    source_port{};
            net::address destination{};
            net::address spec_dst{};
            u32          ifindex = 0;
            u32          length  = 0;
            u8*          data    = nullptr;
        };

        void reset(udp_protocol& owner);
        void release();

        void deliver(const net::address& source_host, net::port source_port,
                     const net::address& destination, const net::address& spec_dst,
                     u32 ifindex, net::packet_view payload);

        bool      push(datagram* value);
        datagram* pop();
        bool      released() const;

        udp_protocol* _owner = nullptr;
        endpoint      _local{};
        endpoint      _peer{};
        bool          _bound     = false;
        bool          _reuse     = false;
        bool          _connected = false;

        mutable core::spinlock _lock{};
        datagram*              _head  = nullptr;
        datagram*              _tail  = nullptr;
        u32                    _count = 0;
        u32                    _bytes = 0;

        /// Blocked receivers; woken by a delivered datagram and by release.
        core::wait_queue _waiters{};
        bool             _released = false;
    };
} // namespace astia::udp
