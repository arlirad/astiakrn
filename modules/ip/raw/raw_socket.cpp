#include "raw_socket.hpp"

#include <astia/api/errno.h>
#include <astia/di/context.hpp>
#include <astia/fs/ready.hpp>
#include <astia/mm/share.hpp>
#include <astia/net/builder.hpp>
#include <astia/net/checksum.hpp>
#include <astia/net/neighbour.hpp>
#include <astia/net/registry.hpp>
#include <astia/net/route.hpp>

#include "../headers/ipv4.hpp"

namespace astia::ip {
    namespace {
        bool to_address(const astia_sockaddr& source, net::address& out) {
            if (source.family != AF_INET || source.len < 8)
                return false;

            const u8 host[4] = {source.data[2], source.data[3], source.data[4],
                                source.data[5]};

            out =
                net::address::from_address(net::address_family::inet, host, sizeof host);

            return out.valid();
        }

        void to_sockaddr(const net::address& source, astia_sockaddr& out) {
            out        = {};
            out.family = AF_INET;
            out.len    = 8;

            for (u32 index = 0; index < 4; ++index) {
                out.data[2 + index] = source.bytes[index];
            }
        }

        u32 read_u32(const u8* bytes) {
            return (static_cast<u32>(bytes[0]) << 24) |
                   (static_cast<u32>(bytes[1]) << 16) |
                   (static_cast<u32>(bytes[2]) << 8) | static_cast<u32>(bytes[3]);
        }

        /// Byte copy for packet buffers, which are not aligned for the header
        /// types (astiakrn#1322): never cast them to a struct pointer.
        void copy_bytes(u8* destination, const void* source, usz count) {
            const auto* from = static_cast<const u8*>(source);

            for (usz index = 0; index < count; ++index) {
                destination[index] = from[index];
            }
        }
    } // namespace

    raw_socket::raw_socket(u32 protocol) : _protocol(protocol) {
        _registered = register_raw_endpoint(*this);
    }

    raw_socket::~raw_socket() {
        if (_registered)
            unregister_raw_endpoint(*this);
    }

    void raw_socket::enqueue(const ipv4_header& header, const net::packet_view& payload) {
        {
            core::spinlock_guard guard(_lock);

            if (_count == queue_depth)
                return; // drop: raw traffic is best effort

            datagram& entry = _queue[(_head + _count) % queue_depth];

            const usz header_bytes = sizeof(ipv4_header);

            for (usz index = 0; index < header_bytes; ++index) {
                entry.data[index] = reinterpret_cast<const u8*>(&header)[index];
            }

            const usz room = sizeof entry.data - header_bytes;

            u32 copied = static_cast<u32>(payload.length);
            if (copied > room)
                copied = static_cast<u32>(room);

            if (copied != 0)
                (void) payload.copy_to(entry.data + header_bytes, copied);

            entry.length = static_cast<u32>(header_bytes) + copied;

            ++_count;
        }

        fs::notify_ready(this);
    }

    fs::file_mode raw_socket::mode() const {
        return fs::file_mode(fs::file_type::socket, fs::default_file_permissions);
    }

    long raw_socket::setsockopt(u32 level, u32 name, span<const u8> value) {
        u32 setting = 0;

        if (level == IPPROTO_IP) {
            switch (name) {
            case IP_TTL:
                if (fs::read_option_word(value, setting) < 0 || setting == 0 ||
                    setting > 255)
                    return -EINVAL;

                _ttl = static_cast<u8>(setting);

                return 0;
            case IP_HDRINCL:
                if (fs::read_option_word(value, setting) < 0)
                    return -EINVAL;

                _hdrincl = setting != 0;

                return 0;
            default:
                return -ENOPROTOOPT;
            }
        }

        return fs::socket::setsockopt(level, name, value);
    }

    long raw_socket::getsockopt(u32 level, u32 name, span<u8> value, u32& length) {
        if (level == IPPROTO_IP) {
            switch (name) {
            case IP_TTL:
                return fs::write_option_word(value, _ttl, length);
            case IP_HDRINCL:
                return fs::write_option_word(value, _hdrincl ? 1u : 0u, length);
            default:
                return -ENOPROTOOPT;
            }
        }

        if (level == SOL_SOCKET && name == SO_TYPE)
            return fs::write_option_word(value, static_cast<u32>(SOCK_RAW), length);

        if (level == SOL_SOCKET && name == SO_ERROR)
            return fs::write_option_word(value, 0u, length);

        return fs::socket::getsockopt(level, name, value, length);
    }

    u16 raw_socket::family() const {
        return AF_INET;
    }

    u32 raw_socket::socket_type() const {
        return SOCK_RAW;
    }

    long raw_socket::local_address(astia_sockaddr& out) const {
        if (!_bound)
            return -EINVAL;

        to_sockaddr(_local, out);

        return 0;
    }

    long raw_socket::peer_address(astia_sockaddr& out) const {
        if (!_connected)
            return -ENOTCONN;

        to_sockaddr(_peer, out);

        return 0;
    }

    long raw_socket::bind(const astia_sockaddr& address, const char*) {
        net::address local{};

        if (!to_address(address, local))
            return -EINVAL;

        _local = local;
        _bound = true;

        return 0;
    }

    long raw_socket::connect(const astia_sockaddr& address, const char*) {
        net::address peer{};

        if (!to_address(address, peer))
            return -EINVAL;

        _peer      = peer;
        _connected = true;

        return 0;
    }

    core::task<i64> raw_socket::sendto(span<const u8>        data,
                                       const astia_sockaddr& destination,
                                       core::cltoken token, bool nonblock) {
        return send_datagram(data, destination, token, nonblock, nullptr);
    }

    core::task<i64> raw_socket::send_datagram(span<const u8>        data,
                                              const astia_sockaddr& destination,
                                              core::cltoken         token, bool,
                                              const fs::ip_pktinfo* ip) {
        if (token.canceled())
            co_return -ECANCELED;

        net::address target{};

        if (_connected)
            target = _peer;
        else if (!to_address(destination, target))
            co_return -EINVAL;

        if (data.empty())
            co_return -EINVAL;

        u8 storage[net::datagram_capacity]{};

        net::packet_builder builder(storage, sizeof storage);

        net::address header_destination = target;

        u8 header_ttl = _ttl;

        if (_hdrincl) {
            if (data.size() < sizeof(ipv4_header))
                co_return -EINVAL;

            ipv4_header header{};

            for (usz index = 0; index < sizeof header; ++index) {
                reinterpret_cast<u8*>(&header)[index] = data[index];
            }

            const usz header_length = static_cast<usz>(header.version_ihl & 0x0f) * 4;
            const usz total_length  = header.total_length.value();

            if ((header.version_ihl >> 4) != 4 || header_length < sizeof header ||
                total_length < header_length || total_length > data.size())
                co_return -EINVAL;

            u8* out = builder.prepend(total_length);
            if (out == nullptr)
                co_return -E2BIG;

            for (usz index = 0; index < total_length; ++index) {
                out[index] = data[index];
            }

            const u8* destination_bytes = header.destination.bytes();

            header_destination = net::address::from_address(
                net::address_family::inet, destination_bytes, ipv4_address::size);
            header_ttl = header.ttl;
        }
        else {
            u8* payload = builder.prepend(data.size());
            if (payload == nullptr)
                co_return -E2BIG;

            for (usz index = 0; index < data.size(); ++index) {
                payload[index] = data[index];
            }
        }

        const auto decision = net::select_route(header_destination);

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

        net::address source = _bound ? _local : decision.value.source;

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

        const u8* host = header_destination.bytes;

        if (header_destination.length == 4 && (host[0] & 0xf0) == 0xe0) {
            link_destination = egress->multicast_address(read_u32(host));

            if (!link_destination.valid())
                co_return -EAFNOSUPPORT;
        }
        else if (header_destination.length == 4 && host[0] == 0xff && host[1] == 0xff &&
                 host[2] == 0xff && host[3] == 0xff) {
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
                span<const u8>(decision.value.next_hop.bytes, 4), token);
            if (!resolved)
                co_return error_errno(resolved.error);

            link_destination = resolved.value;
        }

        if (!_hdrincl) {
            u8* header_bytes = builder.prepend(sizeof(ipv4_header));
            if (header_bytes == nullptr)
                co_return -E2BIG;

            ipv4_header header{};

            header.version_ihl  = 0x45;
            header.total_length = static_cast<u16>(builder.length());
            header.ttl          = header_ttl;
            header.protocol     = static_cast<ip_protocol>(_protocol);
            header.source       = ipv4_address::from_bytes(source.bytes);
            header.destination  = ipv4_address::from_bytes(header_destination.bytes);

            copy_bytes(header_bytes, &header, sizeof header);

            header.checksum_value =
                net::internet_checksum_value(header_bytes, sizeof header);

            copy_bytes(header_bytes, &header, sizeof header);
        }

        core::task<void> operation =
            egress->send(link_destination, net::protocol_id::ipv4, builder.data(), token);

        while (!operation.done()) {
            if (!operation.resume())
                break;
        }

        if (operation.failed())
            co_return error_errno(operation.error());

        co_return static_cast<i64>(data.size());
    }

    core::task<fs::message> raw_socket::recvfrom(span<u8> data, core::cltoken token) {
        fs::message result{};

        if (token.canceled()) {
            result.length = -ECANCELED;

            co_return result;
        }

        core::spinlock_guard guard(_lock);

        if (_count == 0) {
            result.length = -EAGAIN;

            co_return result;
        }

        const datagram& entry = _queue[_head];

        const usz copied = data.size() < entry.length ? data.size() : entry.length;

        for (usz index = 0; index < copied; ++index) {
            data.data()[index] = entry.data[index];
        }

        result.length          = static_cast<i64>(copied);
        result.datagram_length = entry.length;

        if (entry.length >= sizeof(ipv4_header)) {
            ipv4_header header{};

            for (usz index = 0; index < sizeof header; ++index) {
                reinterpret_cast<u8*>(&header)[index] = entry.data[index];
            }

            const net::address source = net::address::from_address(
                net::address_family::inet, header.source.bytes(), ipv4_address::size);

            to_sockaddr(source, result.source);
        }

        _head = (_head + 1) % queue_depth;

        --_count;

        co_return result;
    }

    core::task<i64> raw_socket::sendmsg(span<const u8>                     data,
                                        const astia_sockaddr*              destination,
                                        const mm::shptr<fs::unix_control>& control,
                                        const fs::ip_pktinfo& ip, core::cltoken token,
                                        bool nonblock) {
        if (control)
            co_return -EOPNOTSUPP;

        if (destination == nullptr)
            co_return -EINVAL;

        const auto sent =
            co_await send_datagram(data, *destination, token, nonblock, &ip);

        co_return sent ? sent.value : error_errno(sent.error);
    }

    core::task<fs::message> raw_socket::recvmsg(span<u8> data, core::cltoken token) {
        const auto received = co_await recvfrom(data, token);
        if (!received)
            co_return fs::message{.length = -EIO};

        co_return received.value;
    }

    optional<fs::pollable&> raw_socket::as_pollable() {
        return *this;
    }

    u32 raw_socket::poll(u32 events, u32) {
        core::spinlock_guard guard(_lock);

        u32 ready = POLLOUT;

        if (_count != 0)
            ready |= POLLIN;

        return ready & (events | POLLERR | POLLHUP);
    }

    mm::shptr<fs::file> make_raw_socket(u32 protocol) {
        if (protocol > 255)
            return {};

        mm::shptr<raw_socket> socket = mm::share<raw_socket>(protocol);

        if (!socket || !socket->registered())
            return {};

        return socket;
    }
} // namespace astia::ip
