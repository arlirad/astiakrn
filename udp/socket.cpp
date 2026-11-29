#include "socket.hpp"

#include <astia/api/errno.h>
#include <astia/mm/share.hpp>
#include <astia/net/neighbour.hpp>
#include <astia/net/registry.hpp>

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

        bool to_endpoint(const astia_sockaddr& address, endpoint& out) {
            if (address.family != AF_INET || address.len < 8)
                return false;

            const u8 host[4] = {address.data[2], address.data[3], address.data[4],
                                address.data[5]};

            out.host =
                net::link_address::from_address(net::address_family::inet, host, 4);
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

        core::task<i64> resolve(const endpoint& destination, route& out,
                                core::cltoken token, bool nonblock) {
            net::link*                   link  = nullptr;
            const net::protocol_address* local = nullptr;

            for (u32 device = 0; device < net::devices().count(); ++device) {
                net::link* candidate = net::devices().at(device)->attached();
                if (candidate == nullptr)
                    continue;

                for (u32 index = 0; index < candidate->address_count(); ++index) {
                    const net::protocol_address* address = candidate->address_at(index);

                    if (address == nullptr ||
                        address->protocol != net::protocol_id::ipv4 ||
                        address->length != 4)
                        continue;

                    link  = candidate;
                    local = address;

                    break;
                }

                if (link != nullptr)
                    break;
            }

            if (link == nullptr || local == nullptr)
                co_return -ENETUNREACH;

            const auto resolved = co_await net::discover(
                *link, net::protocol_id::ipv4, span<const u8>(destination.host.bytes, 4),
                token, nonblock);
            if (!resolved)
                co_return error_errno(resolved.error);

            out.egress           = link;
            out.link_destination = resolved.value;
            out.source      = net::link_address::from_address(net::address_family::inet,
                                                              local->bytes, 4);
            out.destination = destination.host;

            co_return 0;
        }

        class udp_socket final : public fs::dgram_sock {
            public:
            udp_socket(udp_protocol& owner, udp::socket& value)
                : _owner(owner), _socket(value) {}

            ~udp_socket() override {
                _owner.destroy(&_socket);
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

            long getsockopt(u32 level, u32 name, u32* value) override {
                if (value == nullptr)
                    return -EINVAL;

                if (level != SOL_SOCKET)
                    return -ENOPROTOOPT;

                switch (name) {
                case SO_ERROR:
                    *value = 0;

                    return 0;
                case SO_TYPE:
                    *value = SOCK_DGRAM;

                    return 0;
                default:
                    return -ENOPROTOOPT;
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

            core::task<i64> sendto(span<const u8> data, const astia_sockaddr& destination,
                                   core::cltoken token, bool nonblock = false) override {
                endpoint remote{};

                if (!to_endpoint(destination, remote))
                    co_return -EINVAL;

                route      path{};
                const auto resolved = co_await resolve(remote, path, token, nonblock);

                if (!resolved)
                    co_return error_errno(resolved.error);

                if (resolved.value < 0)
                    co_return resolved.value;

                path.token = token;

                storage_guard storage{new (std::nothrow) u8[net::datagram_capacity]};
                if (storage.data == nullptr)
                    co_return -ENOMEM;

                net::packet_builder builder(storage.data, net::datagram_capacity);

                const auto sent = co_await _socket.send(builder, data, remote, path);

                co_return sent ? sent.value : error_errno(sent.error);
            }

            core::task<fs::message> recvfrom(span<u8>      data,
                                             core::cltoken token) override {
                fs::message result{};

                endpoint source{};

                const auto received = co_await _socket.receive(data, source, token);

                if (!received) {
                    result.length = error_errno(received.error);

                    co_return result;
                }

                result.length = received.value.length;

                if (result.length >= 0) {
                    result.datagram_length = received.value.datagram_length;

                    to_sockaddr(source, result.source);
                }

                co_return result;
            }

            core::task<i64> sendmsg(span<const u8>                     data,
                                    const astia_sockaddr*              destination,
                                    const mm::shptr<fs::unix_control>& control,
                                    core::cltoken token, bool nonblock = false) override {
                if (control)
                    co_return -EOPNOTSUPP;

                if (destination == nullptr)
                    co_return -EINVAL;

                const auto sent = co_await sendto(data, *destination, token, nonblock);

                co_return sent ? sent.value : error_errno(sent.error);
            }

            core::task<fs::message> recvmsg(span<u8> data, core::cltoken token) override {
                const auto received = co_await recvfrom(data, token);

                if (!received)
                    co_return fs::message{error_errno(received.error), {}, {}, 0};

                co_return received.value;
            }

            private:
            udp_protocol& _owner;
            udp::socket&  _socket;
        };
    } // namespace

    mm::shptr<fs::file> make_socket(udp_protocol& owner) {
        udp::socket* value = owner.create();
        if (value == nullptr)
            return {};

        return mm::share<udp_socket>(owner, *value);
    }
} // namespace astia::udp
