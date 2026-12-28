#include "socket.hpp"

#include <astia/api/errno.h>
#include <astia/core/timeout.hpp>
#include <astia/di/context.hpp>
#include <astia/fs/ready.hpp>
#include <astia/mm/share.hpp>
#include <astia/net/address_helper.hpp>
#include <astia/net/multicast.hpp>
#include <astia/net/neighbour.hpp>
#include <astia/net/registry.hpp>
#include <astia/net/route.hpp>

#include <new>

namespace astia::udp {
    namespace {
        struct storage_guard {
            u8* data = nullptr;

            ~storage_guard() {
                delete[] data;
            }
        };

        template <typename T>
        T drive_value(core::task<T> operation) {
            while (!operation.done()) {
                if (!operation.resume())
                    break;
            }

            return operation.value() ? *operation.value() : T{};
        }

        u32 read_u32(const u8* bytes) {
            return (static_cast<u32>(bytes[0]) << 24) |
                   (static_cast<u32>(bytes[1]) << 16) |
                   (static_cast<u32>(bytes[2]) << 8) | static_cast<u32>(bytes[3]);
        }

        /// The link owning `address`, for IP_ADD_MEMBERSHIP with an explicit
        /// interface.
        net::link* link_with_address(u32 address) {
            const u8 bytes[4] = {static_cast<u8>(address >> 24),
                                 static_cast<u8>(address >> 16),
                                 static_cast<u8>(address >> 8), static_cast<u8>(address)};

            net::registry& registry = *di::current().resolve<net::registry>();

            const u32 count = registry.count();

            for (u32 index = 0; index < count; ++index) {
                net::netdev* device = registry.at(index);

                if (device == nullptr || device->attached() == nullptr)
                    continue;

                if (device->attached()->contains_address(
                        net::protocol_id::ipv4, span<const u8>(bytes, sizeof bytes)))
                    return device->attached();
            }

            return nullptr;
        }

        bool to_endpoint(const astia_sockaddr& address, endpoint& out) {
            if (address.family != AF_INET || address.len < 8)
                return false;

            const u8 host[4] = {address.data[2], address.data[3], address.data[4],
                                address.data[5]};

            out.host = net::address::from_address(net::address_family::inet, host, 4);
            out.port = static_cast<u16>((static_cast<u16>(address.data[0]) << 8) |
                                        address.data[1]);

            return out.host.valid() && out.port.value() != 0;
        }

        void to_sockaddr(const endpoint& endpoint, astia_sockaddr& out) {
            out         = {};
            out.family  = AF_INET;
            out.len     = 8;
            out.data[0] = static_cast<u8>(endpoint.port.value() >> 8);
            out.data[1] = static_cast<u8>(endpoint.port.value() & 0xff);

            for (u32 index = 0; index < 4; ++index) {
                out.data[2 + index] = endpoint.host.bytes[index];
            }
        }

        /// Resolve `destination`, honouring an IP_PKTINFO override: a
        /// non-zero `ifindex` forces the egress interface and a non-zero
        /// `spec_dst` forces the source address (which must belong to that
        /// interface).
        core::task<i64> resolve(const endpoint& destination, route& out,
                                core::cltoken token, bool nonblock,
                                const fs::ip_pktinfo* ip) {
            const auto decision = net::select_route(destination.host);

            if (!decision || decision.value.reject)
                co_return -ENETUNREACH;

            net::link_ref handle = decision.value.egress;

            if (ip != nullptr && ip->ifindex != 0) {
                net::netdev* device =
                    di::current().resolve<net::registry>()->at(ip->ifindex - 1);

                if (device == nullptr || device->attached() == nullptr)
                    co_return -ENODEV;

                handle = net::link_ref::of(*device->attached());
            }

            net::link_lease egress = net::resolve_link(handle);
            if (!egress)
                co_return -ENODEV;

            net::address source = decision.value.source;

            if (ip != nullptr && ip->spec_dst != 0) {
                u8 bytes[4];

                __builtin_memcpy(bytes, &ip->spec_dst, sizeof bytes);

                if (!egress->contains_address(net::protocol_id::ipv4,
                                              span<const u8>(bytes, sizeof bytes)))
                    co_return -EADDRNOTAVAIL;

                source = net::address::from_address(net::address_family::inet, bytes,
                                                    sizeof bytes);
            }

            net::address link_destination{};

            const u8* host = destination.host.bytes;

            if (destination.host.length == 4 && (host[0] & 0xf0) == 0xe0) {
                const net::address link_address =
                    egress->multicast_address(read_u32(host));

                if (!link_address.valid())
                    co_return -EAFNOSUPPORT;

                out.egress           = handle;
                out.link_destination = link_address;
                out.source           = source;
                out.destination      = destination.host;

                co_return 0;
            }

            if (net::is_limited_broadcast(decision.value.next_hop)) {
                u8 bytes[6];

                for (u8& byte : bytes) {
                    byte = 0xff;
                }

                link_destination =
                    net::address::from_packet(bytes, egress->local_address().length);
            }
            else {
                const auto resolved = co_await net::discover(
                    handle, net::protocol_id::ipv4,
                    span<const u8>(decision.value.next_hop.bytes, 4), token, nonblock);
                if (!resolved)
                    co_return error_errno(resolved.error);

                link_destination = resolved.value;
            }

            out.egress           = handle;
            out.link_destination = link_destination;
            out.source           = source;
            out.destination      = destination.host;

            co_return 0;
        }

        class udp_socket final : public fs::dgram_sock, public fs::pollable {
            public:
            udp_socket(udp_protocol& owner, udp::socket& value)
                : _owner(owner), _socket(value) {
                _socket.set_ready_notifier(&udp_socket::on_ready, this);
            }

            ~udp_socket() override {
                _socket.set_ready_notifier(nullptr, nullptr);
                _owner.destroy(&_socket);
            }

            optional<fs::pollable&> as_pollable() override {
                return *this;
            }

            u32 poll(u32 events, u32) override {
                u32 ready = POLLOUT;

                if (_socket.readable())
                    ready |= POLLIN;

                return ready & (events | POLLERR | POLLHUP);
            }

            long setsockopt(u32 level, u32 name, span<const u8> value) override {
                u32 setting = 0;

                if (level == IPPROTO_IP) {
                    if (name == IP_TTL || name == IP_MULTICAST_TTL || name == IP_TOS) {
                        if (fs::read_option_word(value, setting) < 0 || setting > 255)
                            return -EINVAL;

                        if (name == IP_TTL)
                            _ttl = static_cast<u8>(setting);
                        else if (name == IP_MULTICAST_TTL)
                            _multicast_ttl = static_cast<u8>(setting);
                        else
                            _tos = static_cast<u8>(setting);

                        return 0;
                    }

                    if (name == IP_PKTINFO) {
                        if (fs::read_option_word(value, setting) < 0)
                            return -EINVAL;

                        _pktinfo = setting != 0;

                        return 0;
                    }

                    if (name != IP_ADD_MEMBERSHIP && name != IP_DROP_MEMBERSHIP)
                        return -ENOPROTOOPT;

                    if (value.size() < 8)
                        return -EINVAL;

                    const u32 group     = read_u32(value.data());
                    const u32 interface = read_u32(value.data() + 4);

                    if ((group & 0xf0000000u) != 0xe0000000u)
                        return -EINVAL;

                    net::link_ref handle{};

                    if (interface != 0) {
                        net::link* link = link_with_address(interface);
                        if (link == nullptr)
                            return -ENODEV;

                        handle = net::link_ref::of(*link);
                    }
                    else {
                        const auto decision =
                            net::select_route(net::address::from_address(
                                net::address_family::inet, value.data(), 4));

                        if (!decision || decision.value.reject)
                            return -ENETUNREACH;

                        handle = decision.value.egress;
                    }

                    if (name == IP_ADD_MEMBERSHIP)
                        return net::join_multicast(handle, group) ? 0 : -ENOMEM;

                    return net::leave_multicast(handle, group) ? 0 : -EADDRNOTAVAIL;
                }

                if (level != SOL_SOCKET)
                    return -ENOPROTOOPT;

                switch (name) {
                case SO_BROADCAST:
                    if (fs::read_option_word(value, setting) < 0)
                        return -EINVAL;

                    _broadcast = setting != 0;

                    return 0;
                case SO_REUSEADDR:
                case SO_REUSEPORT:
                    if (fs::read_option_word(value, setting) < 0)
                        return -EINVAL;

                    if (name == SO_REUSEADDR)
                        _reuse_address = setting != 0;
                    else
                        _reuse_port = setting != 0;

                    // Applied immediately: bind() can follow at any time.
                    _socket.set_reuse(_reuse_address || _reuse_port);

                    return 0;
                default:
                    // Linger, receive/send timeouts and buffer sizes live in
                    // the shared socket object.
                    return fs::socket::setsockopt(level, name, value);
                }
            }

            u16 family() const override {
                return AF_INET;
            }

            u32 socket_type() const override {
                return SOCK_DGRAM;
            }

            fs::file_mode mode() const override {
                return fs::file_mode(fs::file_type::socket, fs::default_file_permissions);
            }

            long getsockopt(u32 level, u32 name, span<u8> value, u32& length) override {
                if (level == IPPROTO_IP) {
                    switch (name) {
                    case IP_TTL:
                        return fs::write_option_word(value, _ttl, length);
                    case IP_MULTICAST_TTL:
                        return fs::write_option_word(value, _multicast_ttl, length);
                    case IP_TOS:
                        return fs::write_option_word(value, _tos, length);
                    case IP_PKTINFO:
                        return fs::write_option_word(value, _pktinfo ? 1u : 0u, length);
                    default:
                        return -ENOPROTOOPT;
                    }
                }

                if (level != SOL_SOCKET)
                    return -ENOPROTOOPT;

                switch (name) {
                case SO_ERROR:
                    return fs::write_option_word(value, 0, length);
                case SO_TYPE:
                    return fs::write_option_word(value, SOCK_DGRAM, length);
                case SO_BROADCAST:
                    return fs::write_option_word(value, _broadcast ? 1 : 0, length);
                default:
                    return fs::socket::getsockopt(level, name, value, length);
                }
            }

            long local_address(astia_sockaddr& out) const override {
                if (_socket.local().port.value() == 0)
                    return -EINVAL;

                to_sockaddr(_socket.local(), out);

                return 0;
            }

            long peer_address(astia_sockaddr& out) const override {
                if (_socket.peer().port.value() == 0)
                    return -ENOTCONN;

                to_sockaddr(_socket.peer(), out);

                return 0;
            }

            long bind(const astia_sockaddr& address, const char*) override {
                endpoint local{};

                if (!to_endpoint(address, local))
                    return -EINVAL;

                return drive_value(_socket.bind(local));
            }

            long connect(const astia_sockaddr& address, const char*) override {
                endpoint remote{};

                if (!to_endpoint(address, remote))
                    return -EINVAL;

                return drive_value(_socket.connect(remote));
            }

            core::task<i64> send_datagram(span<const u8>        data,
                                          const astia_sockaddr& destination,
                                          core::cltoken token, bool nonblock,
                                          const fs::ip_pktinfo* ip) {
                endpoint remote{};

                if (!to_endpoint(destination, remote))
                    co_return -EINVAL;

                core::timeout_source timeout(token, send_timeout_ns());

                route      path{};
                const auto resolved =
                    co_await resolve(remote, path, timeout.token(), nonblock, ip);

                if (!resolved)
                    co_return timeout.expired() ? -EAGAIN : error_errno(resolved.error);

                if (resolved.value < 0)
                    co_return resolved.value;

                path.token = timeout.token();

                const bool group =
                    remote.host.length == 4 && (remote.host.bytes[0] & 0xf0) == 0xe0;

                path.ttl = group ? _multicast_ttl : _ttl;
                path.tos = _tos;

                if (net::is_limited_broadcast(remote.host) &&
                    net::is_unspecified(_socket.local().host)) {
                    const u8 any[4] = {0, 0, 0, 0};

                    path.source = net::address::from_address(net::address_family::inet,
                                                             any, sizeof any);
                }

                storage_guard storage{new (std::nothrow) u8[net::datagram_capacity]};

                if (storage.data == nullptr)
                    co_return -ENOMEM;

                net::packet_builder builder(storage.data, net::datagram_capacity);

                const auto sent = co_await _socket.send(builder, data, remote, path);

                co_return sent ? sent.value
                               : (timeout.expired() ? -EAGAIN : error_errno(sent.error));
            }

            core::task<i64> sendto(span<const u8> data, const astia_sockaddr& destination,
                                   core::cltoken token, bool nonblock = false) override {
                return send_datagram(data, destination, token, nonblock, nullptr);
            }

            core::task<fs::message> recvfrom(span<u8>      data,
                                             core::cltoken token) override {
                fs::message result{};

                endpoint source{};

                const auto received =
                    co_await _socket.receive(data, source, token, receive_timeout_ns());

                if (!received) {
                    result.length = error_errno(received.error);

                    co_return result;
                }

                result.length = received.value.length;

                if (result.length >= 0) {
                    result.datagram_length = received.value.datagram_length;

                    to_sockaddr(source, result.source);

                    if (received.value.destination.length == 4) {
                        result.has_pktinfo     = true;
                        result.pktinfo.ifindex = received.value.ifindex;

                        __builtin_memcpy(&result.pktinfo.spec_dst,
                                         received.value.spec_dst.bytes, 4);
                        __builtin_memcpy(&result.pktinfo.addr,
                                         received.value.destination.bytes, 4);
                    }
                }

                co_return result;
            }

            core::task<i64> sendmsg(span<const u8>                     data,
                                    const astia_sockaddr*              destination,
                                    const mm::shptr<fs::unix_control>& control,
                                    const fs::ip_pktinfo& ip, core::cltoken token,
                                    bool nonblock = false) override {
                if (control)
                    co_return -EOPNOTSUPP;

                if (destination == nullptr)
                    co_return -EINVAL;

                const auto sent =
                    co_await send_datagram(data, *destination, token, nonblock, &ip);

                co_return sent ? sent.value : error_errno(sent.error);
            }

            core::task<fs::message> recvmsg(span<u8> data, core::cltoken token) override {
                const auto received = co_await recvfrom(data, token);

                if (!received)
                    co_return fs::message{error_errno(received.error), {}, {}, 0};

                fs::message result = received.value;

                if (!_pktinfo)
                    result.has_pktinfo = false;

                co_return result;
            }

            private:
            static void on_ready(void* context) {
                fs::notify_ready(static_cast<udp_socket*>(context));
            }

            udp_protocol& _owner;
            udp::socket&  _socket;
            bool          _broadcast     = false;
            bool          _reuse_address = false;
            bool          _reuse_port    = false;
            u8            _ttl           = 64;
            u8            _multicast_ttl = 1;
            u8            _tos           = 0;
            bool          _pktinfo       = false;
        };
    } // namespace

    mm::shptr<fs::file> make_socket(udp_protocol& owner) {
        udp::socket* value = owner.create();
        if (value == nullptr)
            return {};

        return mm::share<udp_socket>(owner, *value);
    }
} // namespace astia::udp
