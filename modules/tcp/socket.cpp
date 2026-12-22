#include "socket.hpp"

#include <astia/api/errno.h>
#include <astia/arch/entropy.hpp>
#include <astia/arch/timer.hpp>
#include <astia/crypto/random.hpp>
#include <astia/fs/ready.hpp>
#include <astia/log.hpp>
#include <astia/mm/share.hpp>
#include <astia/net/neighbour.hpp>
#include <astia/net/registry.hpp>
#include <astia/net/route.hpp>

#include <new>

namespace astia::tcp {
    namespace {
        /// Diagnostic for #1143: socket-level readv entry/exit, so a read
        /// that never reaches the TCP wait is distinguishable from one
        /// parked in it.  Capped, diagnostic only - not for main.
        constexpr u32 socket_diag_limit = 600;
        u32           socket_diag_count;

        void socket_diag(const char* what, const void* connection, i64 value) {
            if (socket_diag_count >= socket_diag_limit)
                return;

            ++socket_diag_count;

            astia::log::info("TCPDIAG %s conn=%x v=%d", what, connection,
                             static_cast<i32>(value));
        }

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

        core::task<i64> resolve(const endpoint& destination, route& out,
                                core::cltoken token) {
            const auto decision = net::select_route(destination.host);

            if (!decision || decision.value.reject)
                co_return -ENETUNREACH;

            net::link_lease egress = net::resolve_link(decision.value.egress);
            if (!egress)
                co_return -ENODEV;

            const auto resolved = co_await net::discover(
                decision.value.egress, net::protocol_id::ipv4,
                span<const u8>(decision.value.next_hop.bytes, 4), token);
            if (!resolved)
                co_return error_errno(resolved.error);

            out.egress           = decision.value.egress;
            out.link_destination = resolved.value;
            out.source           = decision.value.source;
            out.destination      = destination.host;

            co_return 0;
        }

        class tcp_socket final : public fs::stream_sock,
                                 public fs::readable,
                                 public fs::writable,
                                 public fs::pollable {
            public:
            explicit tcp_socket(tcp_protocol& owner) : _owner(owner) {}

            ~tcp_socket() override {
                detach();

                if (_connection != nullptr) {
                    if (linger_abort())
                        _owner.reset(*_connection);
                    else
                        _owner.close(*_connection);

                    _owner.release(*_connection);
                }
            }

            tcp_socket(tcp_protocol& owner, connection& child)
                : _owner(owner), _connection(&child) {
                attach();
            }

            u16 family() const override {
                return AF_INET;
            }

            u32 socket_type() const override {
                return SOCK_STREAM;
            }

            fs::file_mode mode() const override {
                return fs::file_mode(fs::file_type::socket, fs::default_file_permissions);
            }

            optional<fs::readable&> as_readable() override {
                return *this;
            }

            optional<fs::writable&> as_writable() override {
                return *this;
            }

            optional<fs::pollable&> as_pollable() override {
                return *this;
            }

            core::task<i64> readv(span<const fs::buffer> buffers, u64,
                                  core::cltoken          token, bool) override {
                if (_connection == nullptr)
                    co_return -ENOTCONN;

                socket_diag("readv-enter", _connection, static_cast<i64>(buffers.size()));

                for (usz index = 0; index < buffers.size(); ++index) {
                    const fs::buffer& buffer = buffers[index];

                    if (buffer.length == 0)
                        continue;

                    const auto received = co_await _connection->receive(
                        span<u8>(static_cast<u8*>(buffer.data), buffer.length), token,
                        receive_timeout_ns());

                    socket_diag("readv-exit", _connection,
                                received ? static_cast<i64>(received.value) : -1);

                    co_return received ? received.value : error_errno(received.error);
                }

                co_return 0;
            }

            core::task<i64> writev(span<const fs::buffer> buffers, u64,
                                   core::cltoken          token, bool) override {
                if (_connection == nullptr)
                    co_return -ENOTCONN;

                i64 total = 0;

                for (usz index = 0; index < buffers.size(); ++index) {
                    const fs::buffer& buffer = buffers[index];

                    if (buffer.length == 0)
                        continue;

                    const auto sent = co_await _connection->send(
                        span<const u8>(static_cast<const u8*>(buffer.data),
                                       buffer.length),
                        token, send_timeout_ns());
                    if (!sent) {
                        if (total != 0)
                            break;

                        co_return error_errno(sent.error);
                    }

                    total += sent.value;

                    if (static_cast<usz>(sent.value) < buffer.length)
                        break;
                }

                co_return total;
            }

            u32 poll(u32 events, u32) override {
                if (_connection == nullptr)
                    return 0;

                socket_diag("poll", _connection, events);

                const connection_state state = _connection->state;

                u32 ready = 0;

                if (state == connection_state::listen) {
                    u32 pending;

                    {
                        core::spinlock_guard guard(_connection->wait_lock);

                        pending = _connection->events;
                    }

                    if ((pending & tcp_protocol::event_child) != 0)
                        ready |= POLLIN;
                }
                else if (_connection->buffered() != 0 ||
                         state == connection_state::close_wait ||
                         state == connection_state::closing ||
                         state == connection_state::last_ack ||
                         state == connection_state::closed ||
                         state == connection_state::time_wait)
                    ready |= POLLIN;

                if (state == connection_state::established ||
                    state == connection_state::close_wait)
                    ready |= POLLOUT;

                if (state == connection_state::closed)
                    ready |= POLLHUP;

                return ready & (events | POLLHUP | POLLERR);
            }

            long setsockopt(u32 level, u32 name, span<const u8> value) override {
                u32 setting = 0;

                if (level == SOL_SOCKET) {
                    if (name == SO_REUSEADDR) {
                        if (fs::read_option_word(value, setting) < 0)
                            return -EINVAL;

                        _reuse_address = setting != 0;

                        return 0;
                    }

                    if (name != SO_KEEPALIVE)
                        return fs::socket::setsockopt(level, name, value);

                    if (fs::read_option_word(value, setting) < 0)
                        return -EINVAL;

                    _keepalive = setting != 0;
                }
                else if (level == IPPROTO_IP) {
                    if (name != IP_PKTINFO)
                        return -ENOPROTOOPT;

                    if (fs::read_option_word(value, setting) < 0)
                        return -EINVAL;

                    _pktinfo = setting != 0;
                }
                else if (level == IPPROTO_TCP) {
                    if (fs::read_option_word(value, setting) < 0)
                        return -EINVAL;

                    switch (name) {
                    case TCP_KEEPIDLE:
                        _keepalive_idle = setting == 0 ? 1 : setting;

                        break;
                    case TCP_KEEPINTVL:
                        _keepalive_interval = setting == 0 ? 1 : setting;

                        break;
                    case TCP_KEEPCNT:
                        _keepalive_count = setting == 0 ? 1 : setting;

                        break;
                    case TCP_NODELAY:
                        // Segments leave as soon as the window allows; there
                        // is no Nagle coalescing to disable, so the option is
                        // accepted and reported for compatibility.
                        _nodelay = setting != 0;

                        break;
                    default:
                        return -ENOPROTOOPT;
                    }
                }
                else
                    return -ENOPROTOOPT;

                apply_keepalive();

                return 0;
            }

            long getsockopt(u32 level, u32 name, span<u8> value, u32& length) override {
                if (level == SOL_SOCKET) {
                    switch (name) {
                    case SO_ERROR:
                        // connect() already waits for the handshake, so an
                        // established socket reports no pending error.  A closed
                        // connection reports the reset that ended it.
                        return fs::write_option_word(value,
                                                     _connection != nullptr &&
                                                             _connection->state ==
                                                                 connection_state::closed
                                                         ? static_cast<u32>(ECONNRESET)
                                                         : 0u,
                                                     length);
                    case SO_TYPE:
                        return fs::write_option_word(value, SOCK_STREAM, length);
                    case SO_KEEPALIVE:
                        return fs::write_option_word(value, _keepalive ? 1u : 0u, length);
                    case SO_REUSEADDR:
                        return fs::write_option_word(value, _reuse_address ? 1u : 0u,
                                                     length);
                    default:
                        return fs::socket::getsockopt(level, name, value, length);
                    }
                }

                if (level == IPPROTO_IP) {
                    switch (name) {
                    case IP_PKTINFO:
                        return fs::write_option_word(value, _pktinfo ? 1u : 0u, length);
                    default:
                        return -ENOPROTOOPT;
                    }
                }

                if (level == IPPROTO_TCP) {
                    switch (name) {
                    case TCP_KEEPIDLE:
                        return fs::write_option_word(value, _keepalive_idle, length);
                    case TCP_KEEPINTVL:
                        return fs::write_option_word(value, _keepalive_interval, length);
                    case TCP_KEEPCNT:
                        return fs::write_option_word(value, _keepalive_count, length);
                    case TCP_NODELAY:
                        return fs::write_option_word(value, _nodelay ? 1u : 0u, length);
                    default:
                        return -ENOPROTOOPT;
                    }
                }

                return -ENOPROTOOPT;
            }

            long local_address(astia_sockaddr& out) const override {
                if (_connection != nullptr && _connection->local.port.value() != 0)
                    to_sockaddr(_connection->local, out);
                else if (_bound)
                    to_sockaddr(_local, out);
                else
                    return -EINVAL;

                return 0;
            }

            long peer_address(astia_sockaddr& out) const override {
                if (_connection == nullptr)
                    return -ENOTCONN;

                to_sockaddr(_connection->remote, out);

                return 0;
            }

            long bind(const astia_sockaddr& address, const char*) override {
                if (_bound)
                    return -EINVAL;

                if (!to_endpoint(address, _local))
                    return -EINVAL;

                if (_owner.port_in_use(_local, _reuse_address))
                    return -EADDRINUSE;

                _bound = true;

                return 0;
            }

            long listen(u32 backlog) override {
                if (!_bound)
                    return -EINVAL;

                connection* listener =
                    _owner.listen(_local, backlog, _reuse_address, _connection);

                if (listener == nullptr)
                    return -EADDRINUSE;

                if (_connection == nullptr) {
                    _owner.retain(*listener);

                    _connection = listener;
                }

                attach();
                apply_keepalive();

                return 0;
            }

            core::task<fs::accepted> accept(core::cltoken token) override {
                fs::accepted result{};

                if (_connection == nullptr ||
                    _connection->state != connection_state::listen) {
                    result.fd = -EINVAL;

                    co_return result;
                }

                const auto accepted_child = co_await _connection->accept(token);

                if (!accepted_child || accepted_child.value == nullptr) {
                    result.fd = -ECANCELED;

                    co_return result;
                }

                connection* child = accepted_child.value;

                _owner.retain(*child);

                auto socket = mm::share<tcp_socket>(_owner, *child);

                socket_diag("accept-child", child, 0);

                if (!socket) {
                    _owner.release(*child);

                    result.fd = -ENOMEM;

                    co_return result;
                }

                socket->inherit(*this);
                result.handle = socket;
                result.peer   = to_sockaddr_value(child->remote);

                co_return result;
            }

            long connect(const astia_sockaddr&, const char*) override {
                // The AIO layer uses connect_async; a synchronous caller
                // cannot wait for route discovery or the handshake here.
                return -EOPNOTSUPP;
            }

            core::task<long> connect_async(const astia_sockaddr& address, const char*,
                                           core::cltoken         token) override {
                endpoint remote{};

                if (!to_endpoint(address, remote))
                    co_return -EINVAL;

                route path{};

                const auto resolved = co_await resolve(remote, path, token);
                if (!resolved)
                    co_return error_errno(resolved.error);

                if (resolved.value < 0)
                    co_return resolved.value;

                if (!path.egress || !path.link_destination.valid() ||
                    !path.source.valid() || !path.destination.valid())
                    co_return -ENETUNREACH;

                const bool explicit_port = _bound;

                if (!_bound) {
                    if (_next_port == 0)
                        _next_port = initial_port();

                    _local.host = path.source;
                    _local.port = _next_port++;

                    if (_next_port == 0)
                        _next_port = initial_port();

                    _bound = true;
                }

                connection* created = _owner.connect(
                    _local, remote, path, explicit_port ? _reuse_address : true);

                if (created == nullptr)
                    co_return -EADDRINUSE;

                if (_connection == nullptr) {
                    _owner.retain(*created);

                    _connection = created;
                }

                attach();
                apply_keepalive();

                const auto established = co_await _connection->wait_established(token);

                co_return established ? 0 : error_errno(established.error);
            }

            long shutdown(u32 how) override {
                (void) how;

                if (_connection != nullptr)
                    _owner.close(*_connection);

                return 0;
            }

            core::task<i64> sendmsg(span<const u8>                     data,
                                    const mm::shptr<fs::unix_control>& control,
                                    core::cltoken                      token) override {
                socket_diag("sendmsg", _connection, static_cast<i64>(data.size()));
                if (control)
                    co_return -EOPNOTSUPP;

                if (_connection == nullptr)
                    co_return -ENOTCONN;

                const auto sent =
                    co_await _connection->send(data, token, send_timeout_ns());

                co_return sent ? sent.value : error_errno(sent.error);
            }

            core::task<fs::message> recvmsg(span<u8> data, core::cltoken token) override {
                socket_diag("recvmsg", _connection, static_cast<i64>(data.size()));
                fs::message result{};

                if (_connection == nullptr) {
                    result.length = -ENOTCONN;

                    co_return result;
                }

                const auto received =
                    co_await _connection->receive(data, token, receive_timeout_ns());

                if (!received) {
                    result.length = error_errno(received.error);

                    co_return result;
                }

                result.length = received.value;

                if (result.length >= 0)
                    to_sockaddr(_connection->remote, result.source);

                if (result.length >= 0 && _pktinfo) {
                    result.has_pktinfo = true;

                    if (_connection->local.host.length == 4) {
                        __builtin_memcpy(&result.pktinfo.spec_dst,
                                         _connection->local.host.bytes, 4);
                        __builtin_memcpy(&result.pktinfo.addr,
                                         _connection->local.host.bytes, 4);
                    }

                    net::link_lease lease = net::resolve_link(_connection->egress);

                    if (lease)
                        result.pktinfo.ifindex = net::devices().index_of(*lease);
                }

                co_return result;
            }

            core::task<fs::message> peekmsg(span<u8> data, core::cltoken token) override {
                socket_diag("peekmsg", _connection, static_cast<i64>(data.size()));
                fs::message result{};

                if (_connection == nullptr) {
                    result.length = -ENOTCONN;

                    co_return result;
                }

                const auto peeked =
                    co_await _connection->peek(data, token, receive_timeout_ns());

                if (!peeked) {
                    result.length = error_errno(peeked.error);

                    co_return result;
                }

                result.length = peeked.value;

                if (result.length >= 0)
                    to_sockaddr(_connection->remote, result.source);

                co_return result;
            }

            private:
            void inherit(tcp_socket& parent) {
                _keepalive          = parent._keepalive;
                _keepalive_idle     = parent._keepalive_idle;
                _keepalive_interval = parent._keepalive_interval;
                _keepalive_count    = parent._keepalive_count;
                _reuse_address      = parent._reuse_address;
                _pktinfo            = parent._pktinfo;

                apply_keepalive();
            }

            void apply_keepalive() {
                if (_connection == nullptr)
                    return;

                const u32 hz = astia::arch::timer_hz();

                _owner.configure_keepalive(
                    *_connection, _keepalive, _keepalive_idle * hz,
                    _keepalive_interval * hz,
                    static_cast<u8>(_keepalive_count > 255 ? 255 : _keepalive_count));
            }

            static void on_ready(void* context) {
                auto* socket = static_cast<tcp_socket*>(context);

                fs::notify_ready(socket);
            }

            void attach() {
                if (_connection == nullptr)
                    return;

                _connection->ready_notifier = &tcp_socket::on_ready;
                _connection->ready_context  = this;
            }

            void detach() {
                if (_connection == nullptr || _connection->ready_context != this)
                    return;

                _connection->ready_notifier = nullptr;
                _connection->ready_context  = nullptr;
            }

            static astia_sockaddr to_sockaddr_value(const endpoint& value) {
                astia_sockaddr result{};

                to_sockaddr(value, result);

                return result;
            }

            tcp_protocol& _owner;
            connection*   _connection         = nullptr;
            bool          _keepalive          = false;
            bool          _nodelay            = false;
            bool          _pktinfo            = false;
            u32           _keepalive_idle     = 7200;
            u32           _keepalive_interval = 75;
            u32           _keepalive_count    = 9;
            endpoint      _local{};
            bool          _bound         = false;
            bool          _reuse_address = false;

            /// First ephemeral port of this boot: a fixed value would reuse
            /// the same 5-tuple for every connection and collide with the
            /// peer's stale session state.  Zero means "not chosen yet".
            static u16 initial_port() {
                u32 value = 0;

                if (!astia::crypto::random_bytes(&value, sizeof value))
                    value = static_cast<u32>(astia::arch::timer_ticks()) ^
                            static_cast<u32>(astia::arch::cycle_counter());

                return static_cast<u16>(49152 + value % (65535 - 49152 + 1));
            }

            static inline u16 _next_port = 0;
        };
    } // namespace

    mm::shptr<fs::file> make_socket(tcp_protocol& owner) {
        return mm::share<tcp_socket>(owner);
    }
} // namespace astia::tcp
