#include "tcp.hpp"

#include <astia/arch/entropy.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/timer.hpp>
#include <astia/core/timeout.hpp>
#include <astia/core/timer.hpp>
#include <astia/crypto/random.hpp>
#include <astia/log.hpp>
#include <astia/net/builder.hpp>

#include <new>

#ifdef ASTIA_HOST_TEST
namespace astia::tcp::test_hooks {
    bool fail_next = false;

    void fail_next_transmit() {
        fail_next = true;
    }
} // namespace astia::tcp::test_hooks
#endif

namespace astia::tcp {
    enum class state_lock_mode {
        blocking,
        /// Never wait: the RX path runs in trap context, where the holder of
        /// the protocol lock may be the very context the trap interrupted.
        /// Spinning there deadlocks the CPU, so a contended segment is
        /// dropped and left to TCP retransmission instead.
        nonblocking,
    };

    /// Locks the protocol state, and delivers any wakeups only after the
    /// lock is released: completions may resume a waiter inline, and that
    /// waiter is allowed to re-enter the protocol.
    struct state_scope {
        explicit state_scope(tcp_protocol&   owner,
                             state_lock_mode mode = state_lock_mode::blocking)
            : _owner(owner), _locked(acquire(owner, mode)) {}

        ~state_scope() {
            if (!_locked)
                return;

            connection* list = _owner._wake_head;

            _owner._wake_head = nullptr;

            for (connection* cursor = list; cursor != nullptr;
                 cursor             = cursor->wake_next) {
                cursor->wake_queued = false;
            }

            _owner._state_lock.unlock();
            _gate.unlock();
            _owner.deliver_wakes(list);
        }

        state_scope(const state_scope&)            = delete;
        state_scope& operator=(const state_scope&) = delete;

        bool locked() const {
            return _locked;
        }

        private:
        static bool acquire(tcp_protocol& owner, state_lock_mode mode) {
            if (mode == state_lock_mode::blocking) {
                owner._state_lock.lock();

                return true;
            }

            return owner._state_lock.try_lock();
        }

        tcp_protocol&         _owner;
        arch::interrupt_guard _gate;
        bool                  _locked;
    };

    namespace {
        bool is_ipv4(const net::address& value) {
            return value.family == net::address_family::inet && value.length == 4;
        }

        bool after(u32 left, u32 right) {
            return static_cast<i32>(left - right) > 0;
        }

        u32 min_u32(u32 left, u32 right) {
            return left < right ? left : right;
        }

        u32 max_u32(u32 left, u32 right) {
            return left > right ? left : right;
        }

        /// RFC 5681 initial window guidelines.
        u32 initial_window(u16 smss) {
            if (smss > 2190)
                return 2u * smss;

            if (smss > 1095)
                return 3u * smss;

            return 4u * smss;
        }

        u32 scaled_window(const connection& value, u16 window) {
            return static_cast<u32>(window) << (value.ws_enabled ? value.snd_wscale : 0);
        }

        /// One receive ring per TCB.  The pool lives in module BSS so
        /// protocol instances (including stack-hosted tests) stay small; a
        /// module runs exactly one protocol instance.
        u8 rx_pool[tcp_protocol::max_connections][connection::rx_capacity];

        error_t drive(core::task<error_t> operation) {
            while (!operation.done()) {
                if (!operation.resume())
                    break;
            }

            if (const auto result = operation.value(); result)
                return *result;

            return operation.error();
        }

        u32 read_be32(const u8* bytes) {
            return (static_cast<u32>(bytes[0]) << 24) |
                   (static_cast<u32>(bytes[1]) << 16) |
                   (static_cast<u32>(bytes[2]) << 8) | static_cast<u32>(bytes[3]);
        }

        struct sack_block {
            u32 left  = 0;
            u32 right = 0;
        };

        struct tcp_options {
            u16        mss            = 0;
            bool       sack_permitted = false;
            bool       window_scale   = false;
            u8         ws_shift       = 0;
            bool       timestamp      = false;
            u32        tsval          = 0;
            u32        tsecr          = 0;
            sack_block sack[4]{};
            u8         sack_count = 0;
        };

        tcp_options parse_options(const net::packet_view& payload,
                                  const tcp_header&       header) {
            tcp_options result{};

            const u32 end    = header.data_offset();
            u32       offset = sizeof(tcp_header);

            while (offset < end) {
                u8 kind = 0;

                if (!payload.peek(offset, &kind, 1))
                    return result;

                if (kind == 0)
                    break;

                if (kind == 1) {
                    ++offset;

                    continue;
                }

                u8 length = 0;

                if (!payload.peek(offset + 1, &length, 1) || length < 2 ||
                    offset + length > end)
                    return result;

                if (kind == 2 && length == 4) {
                    u8 value[2]{};

                    if (payload.peek(offset + 2, value, 2))
                        result.mss = static_cast<u16>((static_cast<u16>(value[0]) << 8) |
                                                      value[1]);
                }
                else if (kind == 4 && length == 2) {
                    result.sack_permitted = true;
                }
                else if (kind == 3 && length == 3) {
                    u8 shift = 0;

                    if (payload.peek(offset + 2, &shift, 1)) {
                        result.window_scale = true;
                        result.ws_shift     = shift > 14 ? 14 : shift;
                    }
                }
                else if (kind == 8 && length == 10) {
                    u8 value[8]{};

                    if (payload.peek(offset + 2, value, 8)) {
                        result.timestamp = true;
                        result.tsval     = read_be32(value);
                        result.tsecr     = read_be32(value + 4);
                    }
                }
                else if (kind == 5 && length >= 10) {
                    const u8 count = static_cast<u8>((length - 2) / 8);

                    for (u8 index = 0; index < count && result.sack_count < 4; ++index) {
                        u8 value[8]{};

                        if (!payload.peek(offset + 2 + index * 8, value, 8))
                            break;

                        result.sack[result.sack_count].left  = read_be32(value);
                        result.sack[result.sack_count].right = read_be32(value + 4);

                        ++result.sack_count;
                    }
                }

                offset += length;
            }

            return result;
        }

        u16 negotiated_mss(const tcp_options& options) {
            if (options.mss == 0)
                return 536;

            return options.mss < tcp_protocol::mss ? options.mss : tcp_protocol::mss;
        }

        tcp_pseudo_header pseudo_for(const net::address& source,
                                     const net::address& destination, u16 length) {
            tcp_pseudo_header pseudo{};

            for (u32 index = 0; index < 4; ++index) {
                pseudo.source[index]      = source.bytes[index];
                pseudo.destination[index] = destination.bytes[index];
            }

            pseudo.length = length;

            return pseudo;
        }
    } // namespace

    net::protocol_id tcp_protocol::id() const {
        return net::protocol_id::tcp;
    }

    void tcp_protocol::path_mtu(const net::address& source,
                                const net::address& destination, u16 mtu) {
        // ICMP feedback arrives in trap context like RX: a contended lock
        // must not be waited on there.  Losing the hint only delays path-MTU
        // recovery, so skip it.
        state_scope scope(*this, state_lock_mode::nonblocking);

        if (!scope.locked())
            return;

        // 20-byte IPv4 header plus our 32-byte TCP header ceiling (20 bytes
        // plus the timestamp option).  Keep a sane floor for tiny MTUs.
        if (mtu <= 52)
            return;

        u16 limit = static_cast<u16>(mtu - 52);

        if (limit < connection::min_mss)
            limit = connection::min_mss;

        for (connection& value : _connections) {
            if (!value.used || value.state == connection_state::listen)
                continue;

            if (value.source != source || value.destination != destination)
                continue;

            if (value.max_mss > limit)
                value.max_mss = limit;

            if (value.peer_mss > value.max_mss)
                value.peer_mss = value.max_mss;

            value.mtu_successes = 0;

            const u32 ceiling = connection::unacked_limit * value.peer_mss;

            if (value.cwnd > ceiling)
                value.cwnd = ceiling;
        }
    }

    tcp_protocol::tcp_protocol() {
        static u32 counter = 0;

        // A fixed ISN across boots makes every replayed SYN byte-identical:
        // with the port also fixed, a peer (or its firewall) sees the replay
        // of an old flow instead of a new connection.  Seed from the CSPRNG,
        // with the platform clock as weak material when it is not seeded yet.
        u32 seed = 0;

        if (!crypto::random_bytes(&seed, sizeof seed)) {
            const u64 now = arch::cycle_counter() ^ arch::timer_ticks();

            seed = static_cast<u32>(now) ^ static_cast<u32>(now >> 32) ^
                   (++counter * 0x9e3779b9u);
        }

        _isn_state     = seed;
        _cookie_secret = _isn_state ^ 0x5bf03635u;
    }

    u32 tcp_protocol::next_isn() {
        // SplitMix-style finaliser over a per-connection counter step: the
        // sequence is unpredictable but each incarnation differs.
        _isn_state += 0x9e3779b9u;

        u32 value = _isn_state;

        value ^= value >> 16;
        value *= 0x7feb352du;
        value ^= value >> 15;
        value *= 0x846ca68bu;
        value ^= value >> 16;

        return value == 0 ? 1u : value;
    }

    u32 tcp_protocol::cookie(const endpoint& local, const endpoint& remote, u8 epoch,
                             u8 flags) const {
        u32 hash = 0x811c9dc5u ^ _cookie_secret ^
                   (static_cast<u32>(epoch) * 0x9e3779b9u) ^ flags;

        auto mix = [&hash](u8 byte) { hash = (hash ^ byte) * 0x01000193u; };

        for (u32 index = 0; index < local.host.length; ++index) {
            mix(local.host.bytes[index]);
        }

        for (u32 index = 0; index < remote.host.length; ++index) {
            mix(remote.host.bytes[index]);
        }

        mix(static_cast<u8>(local.port.value() >> 8));
        mix(static_cast<u8>(local.port.value()));
        mix(static_cast<u8>(remote.port.value() >> 8));
        mix(static_cast<u8>(remote.port.value()));

        return (hash << 6) | (flags & 0x3fu);
    }

    bool tcp_protocol::accept_cookie(const endpoint& local, const endpoint& remote,
                                     u32 value) const {
        const u8 flags   = static_cast<u8>(value & 0x3fu);
        const u8 current = static_cast<u8>(cookie_epoch(arch::timer_ticks()));

        for (u8 back = 0; back < 2; ++back) {
            if (cookie(local, remote, static_cast<u8>(current - back), flags) == value)
                return true;
        }

        return false;
    }

    connection* tcp_protocol::allocate() {
        while (true) {
            for (connection& value : _connections) {
                if (value.used || value.refs != 0)
                    continue;

                new (&value) connection();

                value.used      = true;
                value.window    = 4096;
                value.state     = connection_state::closed;
                value.parent    = 0xffff;
                value.owner     = this;
                value.cwnd      = initial_window(mss);
                value.ssthresh  = 65535;
                value.rx_buffer = rx_pool[static_cast<usz>(&value - _connections)];

                return &value;
            }

            // TIME-WAIT connections are safe to discard: the peer has
            // already acknowledged our FIN and duplicate segments are
            // harmless.  Other states stay until their owner closes them.
            if (!evict())
                return nullptr;
        }
    }

    bool tcp_protocol::evict() {
        for (connection& value : _connections) {
            if (!value.used || value.refs != 0 ||
                value.state != connection_state::time_wait)
                continue;

            abort_locked(value);

            return true;
        }

        return false;
    }

    connection* tcp_protocol::listen(endpoint local, u32 backlog, bool reuse_address,
                                     connection* self) {
        state_scope scope(*this);

        if (!local.valid())
            return nullptr;

        if (backlog == 0)
            backlog = 1;

        if (backlog > max_connections - 1)
            backlog = max_connections - 1;

        // A repeated listen() on the same socket only updates the backlog.
        if (self != nullptr && self->used && self->state == connection_state::listen &&
            self->local.port.value() == local.port.value() &&
            self->local.host == local.host) {
            self->backlog = static_cast<u8>(backlog);

            return self;
        }

        if (port_in_use_locked(local, reuse_address))
            return nullptr;

        connection* value = allocate();
        if (value == nullptr)
            return nullptr;

        value->state         = connection_state::listen;
        value->local         = local;
        value->window        = 4096;
        value->backlog       = static_cast<u8>(backlog);
        value->reuse_address = reuse_address;

        return value;
    }

    connection* tcp_protocol::connect(endpoint local, endpoint remote, route path,
                                      bool reuse_address) {
        state_scope scope(*this);

        if (!local.valid() || !remote.valid() || !path.egress || !is_ipv4(path.source) ||
            !is_ipv4(path.destination) || !path.link_destination.valid())
            return nullptr;

        if (port_in_use_locked(local, reuse_address))
            return nullptr;

        connection* value = allocate();
        if (value == nullptr)
            return nullptr;

        value->state            = connection_state::syn_sent;
        value->local            = local;
        value->remote           = remote;
        value->egress           = path.egress;
        value->link_destination = path.link_destination;
        value->source           = path.source;
        value->destination      = path.destination;
        value->reuse_address    = reuse_address;
        value->snd_una          = next_isn();
        value->snd_nxt          = value->snd_una;
        value->rcv_nxt          = 0;

        drive(
            send_segment(*value, flag_syn | flag_ece | flag_cwr, value->snd_una, 0, {}));

        value->snd_nxt = value->snd_una + 1;

        return value;
    }

    connection* tcp_protocol::accept(connection& listener) {
        state_scope scope(*this);

        if (listener.state != connection_state::listen || !listener.used)
            return nullptr;

        const u16 parent = static_cast<u16>(&listener - _connections);

        for (connection& value : _connections) {
            // Only a completed handshake may leave the accept queue: a
            // half-open child is still in syn_received and closing it from
            // the accepted socket tears the handshake down before the
            // peer's final ACK can arrive.
            if (!value.used || value.parent != parent || value.accepted ||
                value.state != connection_state::established)
                continue;

            value.accepted = true;

            return &value;
        }

        return nullptr;
    }

    u32 tcp_protocol::unaccepted_children(const connection& listener) const {
        const u16 parent = static_cast<u16>(&listener - _connections);

        u32 count = 0;

        for (const connection& value : _connections) {
            if (!value.used || value.parent != parent || value.accepted ||
                value.state == connection_state::listen ||
                value.state == connection_state::closed)
                continue;

            ++count;
        }

        return count;
    }

    connection_state tcp_protocol::state_of(connection& value) const {
        arch::interrupt_spinlock_guard guard(_state_lock);

        return value.state;
    }

    u32 tcp_protocol::connection_count() const {
        arch::interrupt_spinlock_guard guard(_state_lock);

        u32 count = 0;

        for (const connection& value : _connections) {
            if (value.used)
                ++count;
        }

        return count;
    }

    connection* tcp_protocol::find_exact(const endpoint& local, const endpoint& remote) {
        for (connection& value : _connections) {
            if (!value.used || value.state == connection_state::listen)
                continue;

            if (value.local.port.value() != local.port.value() ||
                value.remote.port.value() != remote.port.value())
                continue;

            if (value.local.host != local.host || value.remote.host != remote.host)
                continue;

            return &value;
        }

        return nullptr;
    }

    namespace {
        bool wildcard_host(const net::address& host) {
            if (host.length != 4)
                return false;

            for (u32 index = 0; index < host.length; ++index) {
                if (host.bytes[index] != 0)
                    return false;
            }

            return true;
        }

        /// Addresses collide when they are equal, and a wildcard collides
        /// with everything (inet_rcv_saddr_equal with match_wildcard).
        bool hosts_overlap(const net::address& first, const net::address& second) {
            if (wildcard_host(first) || wildcard_host(second))
                return true;

            return first == second;
        }
    } // namespace

    bool tcp_protocol::port_in_use_locked(const endpoint& local,
                                          bool            reuse_address) const {
        if (local.port.value() == 0)
            return false;

        for (const connection& value : _connections) {
            if (!value.used || value.local.port.value() != local.port.value())
                continue;

            if (!hosts_overlap(value.local.host, local.host))
                continue;

            // SO_REUSEADDR waives the conflict with a non-listening TCB
            // (TIME_WAIT, established, ...) only when both sides carry it.
            // A listening socket always owns its port.
            if (reuse_address && value.reuse_address &&
                value.state != connection_state::listen)
                continue;

            return true;
        }

        return false;
    }

    bool tcp_protocol::port_in_use(const endpoint& local, bool reuse_address) const {
        arch::interrupt_spinlock_guard guard(_state_lock);

        return port_in_use_locked(local, reuse_address);
    }

    connection* tcp_protocol::find_listener(const endpoint& local) {
        for (connection& value : _connections) {
            if (!value.used || value.state != connection_state::listen)
                continue;

            if (value.local.port.value() != local.port.value())
                continue;

            // A listener bound to INADDR_ANY matches every local address.
            if (!wildcard_host(value.local.host) && value.local.host != local.host)
                continue;

            return &value;
        }

        return nullptr;
    }

    void tcp_protocol::receive(const net::protocol_packet& packet) {
        state_scope scope(*this, state_lock_mode::nonblocking);

        if (!scope.locked())
            return;

        if (packet.egress == nullptr || packet.payload.length < header_bytes)
            return;

        if (!is_ipv4(packet.source) || !is_ipv4(packet.destination))
            return;

        const tcp_header header = packet.payload.slice<tcp_header>();

        const u32 offset = header.data_offset();

        if (offset < header_bytes || offset > packet.payload.length)
            return;

        if (packet.payload.length > 65535)
            return;

        const auto pseudo = pseudo_for(packet.source, packet.destination,
                                       static_cast<u16>(packet.payload.length));

        if (tcp::checksum(pseudo, packet.payload) != 0)
            return;

        const endpoint local{packet.destination,
                             net::port{header.destination_port.value()}};
        const endpoint remote{packet.source, net::port{header.source_port.value()}};

        connection* value = find_exact(local, remote);

        if (value != nullptr) {
            handle(*value, packet, header, packet.payload);

            return;
        }

        if ((header.flags() & (flag_syn | flag_ack)) == flag_ack) {
            const tcp_options options = parse_options(packet.payload, header);

            connection* listener = find_listener(local);

            if (listener == nullptr ||
                !accept_cookie(local, remote,
                               static_cast<u32>(header.acknowledgement) - 1)) {
                reset_unknown(packet, header);

                return;
            }

            value = allocate();
            if (value == nullptr) {
                reset_unknown(packet, header);

                return;
            }

            const u32 acknowledged = static_cast<u32>(header.acknowledgement);
            const u8  negotiation  = static_cast<u8>((acknowledged - 1) & 0x3fu);

            value->state            = connection_state::established;
            value->local            = local;
            value->remote           = remote;
            value->egress           = net::link_ref::of(*packet.egress);
            value->link_destination = packet.link_source;
            value->source           = packet.destination;
            value->destination      = packet.source;
            value->snd_una          = acknowledged;
            value->snd_nxt          = acknowledged;
            value->rcv_nxt          = static_cast<u32>(header.sequence);
            value->peer_mss         = 536;
            value->max_mss          = 536;
            value->cwnd             = initial_window(536);
            value->sack_ok          = (negotiation & 1) != 0;
            value->ts_enabled       = (negotiation & 2) != 0;
            value->ws_enabled       = (negotiation & 4) != 0;
            value->snd_wscale =
                value->ws_enabled ? static_cast<u8>((negotiation >> 3) & 0x3) : 0;
            value->ecn_enabled      = (negotiation & 0x20) != 0;
            value->peer_window      = scaled_window(*value, header.window);
            value->last_peer_window = header.window;
            value->parent           = static_cast<u16>(listener - _connections);
            value->reuse_address    = listener->reuse_address;

            if (value->ts_enabled && options.timestamp) {
                value->ts_recent       = options.tsval;
                value->ts_recent_valid = true;
            }

            notify(*listener, event_child);

            handle(*value, packet, header, packet.payload);

            return;
        }

        if ((header.flags() & flag_syn) == 0)
            return;

        connection* listener = find_listener(local);
        if (listener == nullptr) {
            reset_unknown(packet, header);

            return;
        }

        const tcp_options options = parse_options(packet.payload, header);

        const bool backlog_full = unaccepted_children(*listener) >= listener->backlog;

        value = backlog_full ? nullptr : allocate();

        if (value == nullptr) {
            // No room for a half-open TCB: answer statelessly with a SYN
            // cookie.  The low bits carry the negotiated extensions.
            u8 negotiation = 0;

            if (options.sack_permitted)
                negotiation |= 1;

            if (options.timestamp)
                negotiation |= 2;

            if (options.window_scale) {
                negotiation |= 4;
                negotiation |= static_cast<u8>((options.ws_shift & 0x3) << 3);
            }

            if ((header.flags() & (flag_ece | flag_cwr)) == (flag_ece | flag_cwr))
                negotiation |= 0x20;

            const u8  epoch = static_cast<u8>(cookie_epoch(arch::timer_ticks()));
            const u32 iss   = cookie(local, remote, epoch, negotiation);

            connection temporary{};

            temporary.local            = local;
            temporary.remote           = remote;
            temporary.egress           = net::link_ref::of(*packet.egress);
            temporary.link_destination = packet.link_source;
            temporary.source           = packet.destination;
            temporary.destination      = packet.source;
            temporary.snd_una          = iss;
            temporary.snd_nxt          = iss + 1;
            temporary.rcv_nxt          = static_cast<u32>(header.sequence) + 1;
            temporary.peer_mss         = 536;
            temporary.max_mss          = 536;
            temporary.cwnd             = initial_window(536);
            temporary.sack_ok          = options.sack_permitted;
            temporary.ts_enabled       = options.timestamp;
            temporary.ws_enabled       = options.window_scale;
            temporary.snd_wscale       = options.window_scale ? options.ws_shift : 0;
            temporary.ecn_enabled      = (negotiation & 0x20) != 0;

            if (options.timestamp) {
                temporary.ts_recent       = options.tsval;
                temporary.ts_recent_valid = true;
            }

            const u16 synack = static_cast<u16>(
                flag_syn | flag_ack |
                (temporary.ecn_enabled ? static_cast<u16>(flag_ece) : 0u));

            drive(send_segment(temporary, synack, iss, temporary.rcv_nxt, {}, false));

            return;
        }

        value->state            = connection_state::syn_received;
        value->local            = local;
        value->remote           = remote;
        value->egress           = net::link_ref::of(*packet.egress);
        value->link_destination = packet.link_source;
        value->source           = packet.destination;
        value->destination      = packet.source;
        value->snd_una          = next_isn();
        value->snd_nxt          = value->snd_una;
        value->rcv_nxt          = static_cast<u32>(header.sequence) + 1;
        value->peer_mss         = negotiated_mss(options);
        value->max_mss          = value->peer_mss;
        value->ws_enabled       = options.window_scale;
        value->snd_wscale       = options.window_scale ? options.ws_shift : 0;
        value->peer_window      = scaled_window(*value, header.window);
        value->last_peer_window = header.window;
        value->cwnd             = initial_window(value->peer_mss);
        value->sack_ok          = options.sack_permitted;
        value->ts_enabled       = options.timestamp;
        value->ecn_enabled =
            (header.flags() & (flag_ece | flag_cwr)) == (flag_ece | flag_cwr);

        if (options.timestamp) {
            value->ts_recent       = options.tsval;
            value->ts_recent_valid = true;
        }

        value->parent        = static_cast<u16>(listener - _connections);
        value->reuse_address = listener->reuse_address;

        const u16 synack = static_cast<u16>(
            flag_syn | flag_ack | (value->ecn_enabled ? static_cast<u16>(flag_ece) : 0u));

        drive(send_segment(*value, synack, value->snd_una, value->rcv_nxt, {}));

        value->snd_nxt = value->snd_una + 1;
    }

    void tcp_protocol::reset_unknown(const net::protocol_packet& packet,
                                     const tcp_header&           header) {
        const u16 flags = header.flags();

        connection value{};

        value.local  = {packet.destination, net::port{header.destination_port.value()}};
        value.remote = {packet.source, net::port{header.source_port.value()}};

        value.egress           = net::link_ref::of(*packet.egress);
        value.link_destination = packet.link_source;
        value.source           = packet.destination;
        value.destination      = packet.source;

        if ((flags & flag_ack) != 0) {
            drive(send_segment(value, flag_rst, static_cast<u32>(header.acknowledgement),
                               0, {}));

            return;
        }

        const u32 data_length = packet.payload.length - header.data_offset();

        u32 advance = data_length;

        if ((flags & flag_syn) != 0)
            ++advance;

        if ((flags & flag_fin) != 0)
            ++advance;

        drive(send_segment(value, flag_rst | flag_ack, 0,
                           static_cast<u32>(header.sequence) + advance, {}));
    }

    void tcp_protocol::handle(connection& value, const net::protocol_packet& packet,
                              const tcp_header& header, net::packet_view payload) {
        (void) packet;

        const u16 flags = header.flags();
        const u32 seq   = static_cast<u32>(header.sequence);
        const u32 ack   = static_cast<u32>(header.acknowledgement);

        if (flags & flag_rst) {
            abort_locked(value);

            return;
        }

        touch_keepalive(value);

        const tcp_options options = parse_options(payload, header);

        if (value.ts_enabled) {
            if (!options.timestamp) {
                // RFC 7323: a synchronized connection expects the option in
                // every non-RST segment; drop it rather than corrupt state.
                return;
            }

            // PAWS: reject segments older than TS.Recent, but still ACK so
            // half-open detection keeps working.
            if (value.ts_recent_valid &&
                static_cast<i32>(options.tsval - value.ts_recent) < 0) {
                drive(send_segment(value, flag_ack, value.snd_nxt, value.rcv_nxt, {}));

                return;
            }
        }

        if (options.timestamp &&
            (!value.ts_recent_valid ||
             static_cast<i32>(options.tsval - value.ts_recent) >= 0) &&
            !after(seq, value.rcv_nxt)) {
            value.ts_recent       = options.tsval;
            value.ts_recent_valid = true;
        }

        const u32  data_offset = header.data_offset();
        const bool has_payload = payload.length > data_offset;

        if ((flags & flag_ack) != 0 && !has_payload)
            flush_delayed_ack(value);

        if (flags & flag_ack) {
            // An ACK beyond SND.NXT is not acceptable (RFC 9293, 3.10.7.4):
            // drop the segment and reassert our sequence view.
            if (after(ack, value.snd_nxt)) {
                drive(send_segment(value, flag_ack, value.snd_nxt, value.rcv_nxt, {}));

                return;
            }

            const bool new_ack = after(ack, value.snd_una);

            // RFC 5681, section 2: duplicate means no new data, no SYN/FIN,
            // outstanding data, and an unchanged advertised window.
            const bool duplicate = !new_ack && ack == value.snd_una &&
                                   value.snd_una != value.snd_nxt && !has_payload &&
                                   (flags & (flag_syn | flag_fin)) == 0 &&
                                   header.window == value.last_peer_window;

            value.last_peer_window = header.window;
            value.peer_window      = scaled_window(value, header.window);

            if (value.persisting && header.window != 0)
                stop_persist(value);

            if (options.sack_count != 0) {
                u32 blocks[2 * 4]{};

                for (u8 index = 0; index < options.sack_count; ++index) {
                    blocks[index * 2]     = options.sack[index].left;
                    blocks[index * 2 + 1] = options.sack[index].right;
                }

                apply_sack(value, blocks, options.sack_count);
            }

            if (new_ack) {
                const u32 acknowledged = ack - value.snd_una;

                value.snd_una = ack;

                value.dup_acks = 0;
                value.retries  = 0;

                if ((flags & flag_ece) == 0)
                    value.ecn_ce_seen = false;

                ++value.mtu_successes;

                if (value.mtu_successes >= connection::mss_probe_acks &&
                    value.peer_mss < value.max_mss) {
                    u32 next = value.peer_mss + connection::mss_probe_step;

                    if (next > value.max_mss)
                        next = value.max_mss;

                    value.peer_mss      = static_cast<u16>(next);
                    value.mtu_successes = 0;
                }

                for (connection::unacked_segment& segment : value.unacked) {
                    if (!segment.used)
                        continue;

                    const u32 end = segment.seq + segment_advance(segment);

                    if (after(end, ack))
                        continue;

                    if (value.rtt_pending && end == value.rtt_seq &&
                        !segment.retransmitted) {
                        const u64 now = arch::timer_ticks();

                        sample_rtt(value,
                                   now > segment.sent_at
                                       ? ticks_to_milliseconds(now - segment.sent_at)
                                       : 0);
                    }

                    segment.used = false;
                }

                refresh_sacked_bytes(value);

                if (value.ts_enabled && options.timestamp && options.tsecr != 0) {
                    const u64 now = arch::timer_ticks();

                    if (now > options.tsecr)
                        sample_rtt(value, ticks_to_milliseconds(now - options.tsecr));
                }

                // RFC 5681, section 3.2: leave fast recovery once the ACK
                // covers everything that was in flight when it started.
                if (value.in_recovery && !after(value.recovery_point, ack)) {
                    value.in_recovery = false;
                    value.cwnd        = value.ssthresh;
                }
                else if (value.in_recovery) {
                    retransmit_hole(value);
                }
                else if (!value.in_recovery && acknowledged != 0) {
                    if (value.cwnd < value.ssthresh) {
                        // Slow start: at most one SMSS per ACK.
                        value.cwnd += min_u32(acknowledged, value.peer_mss);
                    }
                    else {
                        // Congestion avoidance: roughly one SMSS per RTT.
                        const u32 increment = static_cast<u32>(value.peer_mss) *
                                              value.peer_mss /
                                              (value.cwnd == 0 ? 1 : value.cwnd);

                        value.cwnd += increment == 0 ? 1 : increment;
                    }
                }

                const u32 ceiling =
                    connection::unacked_limit * static_cast<u32>(value.peer_mss);

                if (value.cwnd > ceiling)
                    value.cwnd = ceiling;

                stop_keepalive(value);
                restart_timer(value);
                restart_keepalive(value);
            }
            else if (duplicate) {
                ++value.dup_acks;

                if (value.dup_acks == 3) {
                    fast_retransmit(value);
                }
                else if (value.dup_acks > 3 && value.in_recovery) {
                    value.cwnd += value.peer_mss;

                    retransmit_hole(value);
                }
            }

            if (value.ecn_enabled && (flags & flag_ece) != 0 && !value.ecn_ce_seen) {
                const u32 flight = flight_size(value);

                value.ssthresh =
                    max_u32(flight / 2, static_cast<u32>(2) * value.peer_mss);
                value.cwnd        = value.ssthresh;
                value.ecn_ce_seen = true;
                value.ecn_cwr     = true;
            }

            notify(value, event_window);
        }

        if (value.state == connection_state::syn_sent) {
            if ((flags & (flag_syn | flag_ack)) == (flag_syn | flag_ack) &&
                ack == value.snd_nxt) {
                const tcp_options options = parse_options(packet.payload, header);

                value.rcv_nxt          = seq + 1;
                value.peer_mss         = negotiated_mss(options);
                value.max_mss          = value.peer_mss;
                value.ws_enabled       = options.window_scale;
                value.snd_wscale       = options.window_scale ? options.ws_shift : 0;
                value.peer_window      = scaled_window(value, header.window);
                value.last_peer_window = header.window;
                value.cwnd             = initial_window(value.peer_mss);
                value.sack_ok          = options.sack_permitted;
                value.ts_enabled       = options.timestamp;
                value.ecn_enabled      = (flags & flag_ece) != 0;

                if (options.timestamp) {
                    value.ts_recent       = options.tsval;
                    value.ts_recent_valid = true;
                }

                value.state = connection_state::established;

                // RFC 6298, 5.7: once a SYN timeout has backed the RTO off,
                // data transmission starts with at least 3 s.
                if (value.syn_retransmitted && value.rto_ticks < 3000)
                    value.rto_ticks = 3000;

                notify(value, event_established);

                drive(send_segment(value, flag_ack, value.snd_nxt, value.rcv_nxt, {}));
                restart_keepalive(value);
            }

            return;
        }

        if (value.state == connection_state::syn_received) {
            if ((flags & flag_ack) && ack == value.snd_nxt) {
                value.peer_window      = scaled_window(value, header.window);
                value.last_peer_window = header.window;
                value.cwnd             = initial_window(value.peer_mss);
                value.state            = connection_state::established;

                if (value.syn_retransmitted && value.rto_ticks < 3000)
                    value.rto_ticks = 3000;

                notify(value, event_established);

                // An async accept() waits on the listener, so the child
                // becoming acceptable has to wake it.
                if (value.parent != connection::no_parent &&
                    value.parent < max_connections && _connections[value.parent].used)
                    notify(_connections[value.parent], event_child);

                restart_keepalive(value);
            }

            return;
        }

        if (value.state == connection_state::fin_wait_1) {
            if ((flags & flag_ack) && ack == value.snd_nxt)
                value.state = connection_state::fin_wait_2;

            if ((flags & flag_fin) && seq == value.rcv_nxt) {
                value.rcv_nxt += 1;

                notify(value, event_closed);

                drive(send_segment(value, flag_ack, value.snd_nxt, value.rcv_nxt, {}));

                // Our FIN may still be unacknowledged (simultaneous close):
                // that is CLOSING, not TIME-WAIT, until the ACK arrives.
                if (value.snd_una == value.snd_nxt) {
                    enter_time_wait(value);
                }
                else {
                    value.state = connection_state::closing;

                    restart_timer(value);
                }
            }

            return;
        }

        if (value.state == connection_state::closing) {
            if (value.snd_una == value.snd_nxt) {
                enter_time_wait(value);

                return;
            }

            if (flags & flag_fin)
                drive(send_segment(value, flag_ack, value.snd_nxt, value.rcv_nxt, {}));

            return;
        }

        if (value.state == connection_state::fin_wait_2) {
            if ((flags & flag_fin) && seq == value.rcv_nxt) {
                value.rcv_nxt += 1;

                notify(value, event_closed);

                drive(send_segment(value, flag_ack, value.snd_nxt, value.rcv_nxt, {}));

                enter_time_wait(value);
            }

            return;
        }

        if (value.state == connection_state::last_ack) {
            if ((flags & flag_ack) && ack == value.snd_nxt)
                abort_locked(value);

            return;
        }

        if (value.state == connection_state::time_wait) {
            // RFC 9293, 3.10.7.4: restart the 2MSL timer on any segment and
            // acknowledge a retransmitted FIN so the peer can close.
            value.timer_armed = false;

            core::detail::disarm_timer(&value);

            if (core::detail::arm_timer_callback(
                    &value, time_wait_trampoline,
                    milliseconds_to_nanoseconds(connection::time_wait_ticks)))
                value.timer_armed = true;
            else
                abort_locked(value);

            if (flags & (flag_syn | flag_fin))
                drive(send_segment(value, flag_ack, value.snd_nxt, value.rcv_nxt, {}));

            return;
        }

        if (value.state != connection_state::established &&
            value.state != connection_state::close_wait)
            return;

        const auto data = payload.slice(data_offset, payload.length - data_offset);

        if (data.length != 0) {
            bool immediate = seq != value.rcv_nxt;
            if (!immediate) {
                const u32 accepted = queue(value, data);
                if (accepted != 0) {
                    value.rcv_nxt += accepted;

                    drain_pending(value);

                    notify(value, event_data);
                }

                if (value.delayed_ack || value.rx_space() == 0)
                    immediate = true;
            }
            else if (after(seq, value.rcv_nxt)) {
                store_pending(value, seq, data);
            }

            if (immediate || (flags & flag_fin) != 0 || !arm_delayed_ack(value))
                drive(send_segment(value, flag_ack, value.snd_nxt, value.rcv_nxt, {}));
        }
        else if (!(flags & (flag_syn | flag_fin)) &&
                 (seq != value.rcv_nxt || value.rx_space() > value.advertised_window)) {
            // An out-of-window empty segment is a zero-window probe; a
            // reopened window also needs an ACK so the peer can resume.
            drive(send_segment(value, flag_ack, value.snd_nxt, value.rcv_nxt, {}));
        }

        if (flags & flag_fin) {
            if (seq + data.length == value.rcv_nxt) {
                value.rcv_nxt += 1;
                value.state = connection_state::close_wait;

                // EOF is a readiness event like any other: a reader or a
                // poll/select waiter parked on this connection must learn the
                // peer closed even when the FIN carried no data.
                notify(value, event_closed);

                drive(send_segment(value, flag_ack, value.snd_nxt, value.rcv_nxt, {}));
            }
        }
    }

    u32 tcp_protocol::flight_size(const connection& value) const {
        return value.snd_nxt - value.snd_una;
    }

    u32 tcp_protocol::build_options(const connection& value, u16 flags, u8* out) const {
        const bool syn = (flags & flag_syn) != 0;

        u32 length = 0;

        if (syn) {
            out[length++] = 2; // MSS
            out[length++] = 4;
            out[length++] = static_cast<u8>(mss >> 8);
            out[length++] = static_cast<u8>(mss & 0xff);

            // Window scaling is negotiated only in the handshake.  Our SYN
            // always offers it; the SYN-ACK answers only when the peer did.
            if ((flags & flag_ack) == 0 || value.ws_enabled) {
                out[length++] = 3;
                out[length++] = 3;
                out[length++] = connection::window_shift;
            }

            out[length++] = 4; // SACK-permitted
            out[length++] = 2;
        }

        if (value.ts_enabled || (syn && (flags & flag_ack) == 0)) {
            const u32 tsval = static_cast<u32>(arch::timer_ticks());
            const u32 tsecr =
                ((flags & flag_ack) != 0 && value.ts_recent_valid) ? value.ts_recent : 0;

            out[length++] = 8;
            out[length++] = 10;
            out[length++] = static_cast<u8>(tsval >> 24);
            out[length++] = static_cast<u8>(tsval >> 16);
            out[length++] = static_cast<u8>(tsval >> 8);
            out[length++] = static_cast<u8>(tsval);
            out[length++] = static_cast<u8>(tsecr >> 24);
            out[length++] = static_cast<u8>(tsecr >> 16);
            out[length++] = static_cast<u8>(tsecr >> 8);
            out[length++] = static_cast<u8>(tsecr);
        }

        if (!syn && value.sack_ok) {
            u32 blocks[2 * 4]{};

            const u8 count = sack_blocks(value, blocks, value.ts_enabled ? 3 : 4);

            if (count != 0) {
                out[length++] = 5;
                out[length++] = static_cast<u8>(2 + count * 8);

                for (u8 index = 0; index < count; ++index) {
                    for (u32 edge = 0; edge < 2; ++edge) {
                        const u32 block = blocks[index * 2 + edge];

                        out[length++] = static_cast<u8>(block >> 24);
                        out[length++] = static_cast<u8>(block >> 16);
                        out[length++] = static_cast<u8>(block >> 8);
                        out[length++] = static_cast<u8>(block);
                    }
                }
            }
        }

        while ((length % 4) != 0) {
            out[length++] = 1;
        } // NOP padding

        return length;
    }

    u8 tcp_protocol::sack_blocks(const connection& value, u32* out, u8 limit) const {
        struct range {
            u32 left  = 0;
            u32 right = 0;
        };

        range ranges[connection::pending_limit]{};

        u8 count = 0;

        for (const connection::pending_segment& pending : value.pending) {
            if (!pending.used)
                continue;

            range next{pending.seq, pending.seq + pending.length};

            bool merged = false;

            for (u8 index = 0; index < count; ++index) {
                if (next.left <= ranges[index].right &&
                    ranges[index].left <= next.right) {
                    ranges[index].left =
                        next.left < ranges[index].left ? next.left : ranges[index].left;
                    ranges[index].right = next.right > ranges[index].right
                                              ? next.right
                                              : ranges[index].right;
                    merged              = true;

                    break;
                }
            }

            if (!merged && count < connection::pending_limit)
                ranges[count++] = next;
        }

        // Coalesce ranges that became adjacent after insertion.
        for (u8 first = 0; first < count; ++first) {
            for (u8 second = static_cast<u8>(first + 1); second < count;) {
                if (ranges[first].left <= ranges[second].right &&
                    ranges[second].left <= ranges[first].right) {
                    if (ranges[second].left < ranges[first].left)
                        ranges[first].left = ranges[second].left;

                    if (ranges[second].right > ranges[first].right)
                        ranges[first].right = ranges[second].right;

                    ranges[second] = ranges[static_cast<u8>(count - 1)];

                    --count;
                }
                else {
                    ++second;
                }
            }
        }

        // RFC 2018: the block containing the segment that triggered the ACK
        // must be reported first.
        if (value.sack_recent) {
            for (u8 index = 1; index < count; ++index) {
                if (ranges[index].left <= value.sack_recent_seq &&
                    value.sack_recent_seq < ranges[index].right) {
                    const range swap = ranges[0];

                    ranges[0]     = ranges[index];
                    ranges[index] = swap;

                    break;
                }
            }
        }

        const u8 emitted = count < limit ? count : limit;

        for (u8 index = 0; index < emitted; ++index) {
            out[index * 2]     = ranges[index].left;
            out[index * 2 + 1] = ranges[index].right;
        }

        return emitted;
    }

    void tcp_protocol::apply_sack(connection& value, const u32* blocks, u8 count) {
        for (connection::unacked_segment& segment : value.unacked) {
            if (!segment.used)
                continue;

            const u32 left  = segment.seq;
            const u32 right = segment.seq + segment_advance(segment);

            for (u8 index = 0; index < count; ++index) {
                const u32 block_left  = blocks[index * 2];
                const u32 block_right = blocks[index * 2 + 1];

                if (static_cast<i32>(left - block_left) >= 0 &&
                    static_cast<i32>(right - block_right) <= 0) {
                    segment.sacked = true;

                    break;
                }
            }
        }

        refresh_sacked_bytes(value);
    }

    void tcp_protocol::refresh_sacked_bytes(connection& value) {
        u32 total = 0;

        for (const connection::unacked_segment& segment : value.unacked) {
            if (segment.used && segment.sacked)
                total += segment_advance(segment);
        }

        value.sacked_bytes = total;
    }

    void tcp_protocol::restart_timer(connection& value) {
        core::detail::disarm_timer(&value);

        value.timer_armed = false;

        bool outstanding = false;

        for (const connection::unacked_segment& segment : value.unacked) {
            if (segment.used) {
                outstanding = true;

                break;
            }
        }

        if (!outstanding)
            return;

        if (core::detail::arm_timer_callback(
                &value, retransmit_trampoline,
                milliseconds_to_nanoseconds(value.rto_ticks)))
            value.timer_armed = true;
    }

    void tcp_protocol::sample_rtt(connection& value, u64 sample) {
        value.rtt_pending = false;

        if (sample == 0)
            return;

        if (!value.rtt_valid) {
            value.srtt_ticks   = sample;
            value.rttvar_ticks = sample / 2;
            value.rtt_valid    = true;
        }
        else {
            const u64 delta = value.srtt_ticks > sample ? value.srtt_ticks - sample
                                                        : sample - value.srtt_ticks;

            value.rttvar_ticks = (3 * value.rttvar_ticks + delta) / 4;
            value.srtt_ticks   = (7 * value.srtt_ticks + sample) / 8;
        }

        // RFC 6298, 2.3-2.4: RTO = SRTT + max(G, 4*RTTVAR), floored at 1 s.
        const u64 variance = value.rttvar_ticks < 1 ? 1 : 4 * value.rttvar_ticks;

        u64 rto = value.srtt_ticks + variance;

        if (rto < connection::min_rto_ticks)
            rto = connection::min_rto_ticks;

        if (rto > connection::max_rto_ticks)
            rto = connection::max_rto_ticks;

        value.rto_ticks = rto;
    }

    void tcp_protocol::fast_retransmit(connection& value) {
        connection::unacked_segment* lost = nullptr;

        for (connection::unacked_segment& segment : value.unacked) {
            if (!segment.used || segment.seq != value.snd_una)
                continue;

            lost = &segment;

            break;
        }

        const u32 flight = flight_size(value);

        value.ssthresh       = max_u32(flight / 2, static_cast<u32>(2) * value.peer_mss);
        value.cwnd           = value.ssthresh + static_cast<u32>(3) * value.peer_mss;
        value.recovery_point = value.snd_nxt;
        value.in_recovery    = true;
        value.rtt_pending    = false;

        const u32 ceiling = connection::unacked_limit * static_cast<u32>(value.peer_mss);

        if (value.cwnd > ceiling)
            value.cwnd = ceiling;

        if (lost == nullptr)
            return;

        lost->retransmitted = true;
        lost->recovery_sent = true;

        transmit_queued(value, *lost);

        restart_timer(value);
    }

    void tcp_protocol::retransmit_hole(connection& value) {
        // RFC 6675-style NextSeg: the first un-SACKed segment that has not
        // already been repaired in this recovery episode.
        for (connection::unacked_segment& segment : value.unacked) {
            if (!segment.used || segment.sacked || segment.recovery_sent)
                continue;

            segment.recovery_sent = true;

            transmit_queued(value, segment);

            return;
        }
    }

    void tcp_protocol::transmit_queued(connection&                  value,
                                       connection::unacked_segment& segment) {
        u16 chunk = segment.length;

        if (value.peer_mss != 0 && chunk > value.peer_mss)
            chunk = value.peer_mss;

        const error_t transmitted =
            drive(send_segment(value, segment.flags, segment.seq, value.rcv_nxt,
                               span<const u8>(segment.data, chunk), false));

        if (transmitted != error_t::enone || chunk == segment.length)
            return;

        // PMTU shrank under a queued segment: keep the unsent suffix queued
        // at its advanced sequence number.
        const u16 remaining = static_cast<u16>(segment.length - chunk);

        for (u16 index = 0; index < remaining; ++index) {
            segment.data[index] = segment.data[index + chunk];
        }

        segment.seq += chunk;
        segment.length  = remaining;
        segment.sent_at = arch::timer_ticks();
    }

    void tcp_protocol::enter_time_wait(connection& value) {
        value.state           = connection_state::time_wait;
        value.retries         = 0;
        value.dup_acks        = 0;
        value.in_recovery     = false;
        value.rtt_pending     = false;
        value.persisting      = false;
        value.keepalive_armed = false;
        value.ack_timer_armed = false;
        value.delayed_ack     = false;

        for (connection::unacked_segment& segment : value.unacked) {
            segment.used = false;
        }

        core::detail::disarm_timer(&value);

        value.timer_armed = false;

        // If no timer source exists we cannot honour the 2MSL quiet period;
        // releasing the TCB beats keeping a stale endpoint forever.
        if (core::detail::arm_timer_callback(
                &value, time_wait_trampoline,
                milliseconds_to_nanoseconds(connection::time_wait_ticks)))
            value.timer_armed = true;
        else
            abort_locked(value);
    }

    void tcp_protocol::expire_time_wait(connection& value) {
        state_scope scope(*this);

        if (value.used && value.state == connection_state::time_wait)
            abort_locked(value);
    }

    void tcp_protocol::time_wait_trampoline(void* context) {
        auto* value = static_cast<connection*>(context);

        if (value != nullptr && value->owner != nullptr)
            value->owner->expire_time_wait(*value);
    }

    void tcp_protocol::start_persist(connection& value) {
        if (value.persisting || value.timer_armed)
            return;

        value.persisting    = true;
        value.persist_ticks = connection::initial_persist_ticks;

        if (core::detail::arm_timer_callback(
                &value, persist_trampoline,
                milliseconds_to_nanoseconds(value.persist_ticks)))
            value.timer_armed = true;
        else
            value.persisting = false;
    }

    void tcp_protocol::stop_persist(connection& value) {
        if (!value.persisting)
            return;

        core::detail::disarm_timer(&value);

        value.persisting    = false;
        value.timer_armed   = false;
        value.persist_ticks = connection::initial_persist_ticks;
    }

    void tcp_protocol::persist(connection& value) {
        state_scope scope(*this);

        value.timer_armed = false;

        if (!value.used || !value.persisting)
            return;

        if ((value.state != connection_state::established &&
             value.state != connection_state::close_wait) ||
            value.peer_window != 0 || value.snd_una != value.snd_nxt) {
            value.persisting = false;

            return;
        }

        // An empty ACK one sequence below SND.UNA is outside the peer's
        // window, so it must answer with its current window (RFC 9293,
        // 3.8.6.1) without consuming sequence space.
        drive(send_segment(value, flag_ack, value.snd_nxt - 1, value.rcv_nxt, {}));

        value.persist_ticks = value.persist_ticks < connection::max_persist_ticks / 2
                                  ? value.persist_ticks * 2
                                  : connection::max_persist_ticks;

        if (core::detail::arm_timer_callback(
                &value, persist_trampoline,
                milliseconds_to_nanoseconds(value.persist_ticks)))
            value.timer_armed = true;
        else
            value.persisting = false;
    }

    void tcp_protocol::persist_trampoline(void* context) {
        auto* value = static_cast<connection*>(context);

        if (value != nullptr && value->owner != nullptr)
            value->owner->persist(*value);
    }

    void tcp_protocol::configure_keepalive(connection& value, bool enabled,
                                           u32 idle_ticks, u32 interval_ticks, u8 count) {
        state_scope scope(*this);

        stop_keepalive(value);

        value.keepalive_enabled        = enabled;
        value.keepalive_idle_ticks     = idle_ticks == 0 ? 1 : idle_ticks;
        value.keepalive_interval_ticks = interval_ticks == 0 ? 1 : interval_ticks;
        value.keepalive_count          = count;
        value.keepalive_probes         = 0;

        restart_keepalive(value);
    }

    bool tcp_protocol::arm_delayed_ack(connection& value) {
        value.delayed_ack = true;

        if (value.ack_timer_armed || value.timer_armed)
            return true;

        if (!core::detail::arm_timer_callback(
                &value, delayed_ack_trampoline,
                milliseconds_to_nanoseconds(connection::delayed_ack_ticks)))
            return false;

        value.timer_armed     = true;
        value.ack_timer_armed = true;

        return true;
    }

    void tcp_protocol::flush_delayed_ack(connection& value) {
        if (!value.delayed_ack)
            return;

        value.delayed_ack = false;

        if (value.ack_timer_armed) {
            core::detail::disarm_timer(&value);

            value.timer_armed     = false;
            value.ack_timer_armed = false;
        }

        drive(send_segment(value, flag_ack, value.snd_nxt, value.rcv_nxt, {}));
    }

    void tcp_protocol::delayed_ack_fire(connection& value) {
        state_scope scope(*this);

        value.timer_armed     = false;
        value.ack_timer_armed = false;

        if (!value.used || !value.delayed_ack)
            return;

        value.delayed_ack = false;

        drive(send_segment(value, flag_ack, value.snd_nxt, value.rcv_nxt, {}));
    }

    void tcp_protocol::delayed_ack_trampoline(void* context) {
        auto* value = static_cast<connection*>(context);

        if (value != nullptr && value->owner != nullptr)
            value->owner->delayed_ack_fire(*value);
    }

    void tcp_protocol::restart_keepalive(connection& value) {
        if (!value.keepalive_enabled || value.keepalive_armed)
            return;

        if (value.state != connection_state::established &&
            value.state != connection_state::close_wait)
            return;

        if (value.timer_armed || value.persisting || value.snd_una != value.snd_nxt)
            return;

        if (core::detail::arm_timer_callback(
                &value, keepalive_trampoline,
                milliseconds_to_nanoseconds(value.keepalive_idle_ticks))) {
            value.timer_armed     = true;
            value.keepalive_armed = true;
        }
    }

    void tcp_protocol::touch_keepalive(connection& value) {
        value.keepalive_probes = 0;

        if (value.keepalive_armed) {
            core::detail::disarm_timer(&value);

            value.timer_armed     = false;
            value.keepalive_armed = false;
        }

        restart_keepalive(value);
    }

    void tcp_protocol::stop_keepalive(connection& value) {
        if (!value.keepalive_armed)
            return;

        core::detail::disarm_timer(&value);

        value.timer_armed     = false;
        value.keepalive_armed = false;
    }

    void tcp_protocol::keepalive(connection& value) {
        state_scope scope(*this);

        value.timer_armed     = false;
        value.keepalive_armed = false;

        if (!value.used || !value.keepalive_enabled ||
            (value.state != connection_state::established &&
             value.state != connection_state::close_wait))
            return;

        if (value.snd_una != value.snd_nxt) {
            restart_keepalive(value);

            return;
        }

        ++value.keepalive_probes;

        if (value.keepalive_probes > value.keepalive_count) {
            abort_locked(value);

            return;
        }

        // One sequence below SND.UNA: the peer must answer with an ACK.
        drive(send_segment(value, flag_ack, value.snd_nxt - 1, value.rcv_nxt, {}));

        if (core::detail::arm_timer_callback(
                &value, keepalive_trampoline,
                milliseconds_to_nanoseconds(value.keepalive_interval_ticks))) {
            value.timer_armed     = true;
            value.keepalive_armed = true;
        }
    }

    void tcp_protocol::keepalive_trampoline(void* context) {
        auto* value = static_cast<connection*>(context);

        if (value != nullptr && value->owner != nullptr)
            value->owner->keepalive(*value);
    }

    u32 tcp_protocol::queue(connection& value, net::packet_view payload) {
        arch::interrupt_spinlock_guard guard(value.rx_lock);

        const span<const u8> segments[2] = {payload.first, payload.second};

        const u32 limit  = value.rx_capacity - value.rx_count;
        u32       copied = 0;

        for (const span<const u8>& segment : segments) {
            for (usz index = 0; index < segment.size() && copied < limit; ++index) {
                const u32 position = (value.rx_head + copied) % connection::rx_capacity;

                value.rx_buffer[position] = segment.data()[index];

                ++copied;
            }
        }

        value.rx_head = (value.rx_head + copied) % connection::rx_capacity;
        value.rx_count += copied;

        return copied;
    }

    bool tcp_protocol::store_pending(connection& value, u32 seq,
                                     net::packet_view payload) {
        if (payload.length > mss)
            return false;

        for (connection::pending_segment& pending : value.pending) {
            if (pending.used)
                continue;

            pending.used   = true;
            pending.seq    = seq;
            pending.length = static_cast<u16>(payload.length);

            value.sack_recent_seq = seq;
            value.sack_recent     = true;

            if (!payload.copy_to(pending.data, payload.length)) {
                pending.used = false;

                return false;
            }

            return true;
        }

        return false;
    }

    void tcp_protocol::drain_pending(connection& value) {
        bool progress = true;

        while (progress) {
            progress = false;

            for (connection::pending_segment& pending : value.pending) {
                if (!pending.used || pending.seq != value.rcv_nxt)
                    continue;

                if (pending.length > value.rx_space())
                    continue;

                queue(value,
                      net::packet_view{span<const u8>(pending.data, pending.length)});

                value.rcv_nxt += pending.length;
                pending.used = false;
                progress     = true;
            }
        }
    }

    i64 tcp_protocol::pop(connection& value, span<u8> data) {
        arch::interrupt_spinlock_guard guard(value.rx_lock);

        if (value.rx_count == 0)
            return -EAGAIN;

        const u32 count =
            value.rx_count < data.size() ? value.rx_count : static_cast<u32>(data.size());

        for (u32 index = 0; index < count; ++index) {
            const u32 position = (value.rx_tail + index) % connection::rx_capacity;

            data.data()[index] = value.rx_buffer[position];
        }

        value.rx_tail = (value.rx_tail + count) % connection::rx_capacity;
        value.rx_count -= count;

        return count;
    }

    i64 tcp_protocol::try_send(connection& value, span<const u8> data) {
        state_scope scope(*this);

        if (value.state != connection_state::established)
            return -ENOTCONN;

        u32 offset = 0;

        while (offset < data.size()) {
            if (value.persisting && value.peer_window != 0)
                stop_persist(value);

            u32 tracked = 0;

            for (const connection::unacked_segment& segment : value.unacked) {
                if (segment.used)
                    ++tracked;
            }

            // Every byte must land in a retransmission slot; otherwise a
            // lost untracked segment could never be repaired.
            const u32 capacity = (connection::unacked_limit - tracked) * value.peer_mss;
            if (capacity == 0)
                break;

            const u32 flight = value.snd_nxt - value.snd_una;
            const u32 delivered =
                flight > value.sacked_bytes ? flight - value.sacked_bytes : 0;
            const u32 cwnd_available =
                value.cwnd > delivered ? value.cwnd - delivered : 0;
            const u32 window_available =
                value.peer_window > flight ? value.peer_window - flight : 0;
            const u32 available =
                cwnd_available < window_available ? cwnd_available : window_available;
            const u32 sendable = available < capacity ? available : capacity;

            if (sendable == 0) {
                if (value.peer_window == 0 && flight == 0) {
                    stop_keepalive(value);
                    start_persist(value);
                }

                break;
            }

            stop_keepalive(value);

            usz chunk = data.size() - offset;

            if (chunk > value.peer_mss)
                chunk = value.peer_mss;

            if (chunk > sendable)
                chunk = sendable;

            if (chunk == 0)
                break;

            const error_t transmitted = drive(
                send_segment(value, flag_ack | flag_psh, value.snd_nxt, value.rcv_nxt,
                             span<const u8>(data.data() + offset, chunk)));

            if (transmitted != error_t::enone)
                return offset == 0 ? static_cast<i64>(error_errno(transmitted))
                                   : static_cast<i64>(offset);

            value.snd_nxt += static_cast<u32>(chunk);
            offset += static_cast<u32>(chunk);
        }

        return static_cast<i64>(offset);
    }

    i64 tcp_protocol::try_peek(connection& value, span<u8> data) {
        arch::interrupt_spinlock_guard guard(value.rx_lock);

        if (value.rx_count == 0)
            return -EAGAIN;

        const u32 count =
            value.rx_count < data.size() ? value.rx_count : static_cast<u32>(data.size());

        for (u32 index = 0; index < count; ++index) {
            const u32 position = (value.rx_tail + index) % connection::rx_capacity;

            data.data()[index] = value.rx_buffer[position];
        }

        return count;
    }

    i64 tcp_protocol::try_receive(connection& value, span<u8> data) {
        const i64 result = pop(value, data);
        if (result <= 0)
            return result;

        state_scope scope(*this);

        if (value.state != connection_state::established &&
            value.state != connection_state::close_wait)
            return result;

        if (value.delayed_ack) {
            flush_delayed_ack(value);

            return result;
        }

        // Draining the ring reopens the advertised window.  Tell the peer
        // now instead of waiting for its persist timer; coalesce small
        // reads so each byte does not generate an ACK.
        const u32 space = value.rx_space();

        if (space > value.advertised_window &&
            (value.advertised_window < value.peer_mss ||
             space - value.advertised_window >= value.peer_mss))
            drive(send_segment(value, flag_ack, value.snd_nxt, value.rcv_nxt, {}));

        return result;
    }

    void tcp_protocol::close(connection& value) {
        state_scope scope(*this);

        if (value.state == connection_state::established) {
            stop_persist(value);
            stop_keepalive(value);

            drive(send_segment(value, flag_fin | flag_ack, value.snd_nxt, value.rcv_nxt,
                               {}));

            value.snd_nxt += 1;
            value.state = connection_state::fin_wait_1;

            return;
        }

        if (value.state == connection_state::close_wait) {
            stop_persist(value);
            stop_keepalive(value);

            drive(send_segment(value, flag_fin | flag_ack, value.snd_nxt, value.rcv_nxt,
                               {}));

            value.snd_nxt += 1;
            value.state = connection_state::last_ack;

            return;
        }

        abort_locked(value);
    }

    void tcp_protocol::abort(connection& value) {
        state_scope scope(*this);

        abort_locked(value);
    }

    void tcp_protocol::link_down(const net::link_ref& egress) {
        state_scope scope(*this);

        if (!egress)
            return;

        for (connection& value : _connections) {
            if (!value.used || value.egress != egress)
                continue;

            abort_locked(value);
        }
    }

    void tcp_protocol::reset(connection& value) {
        state_scope scope(*this);

        if (value.state == connection_state::established ||
            value.state == connection_state::close_wait ||
            value.state == connection_state::fin_wait_1 ||
            value.state == connection_state::fin_wait_2 ||
            value.state == connection_state::closing)
            drive(send_segment(value, flag_rst | flag_ack, value.snd_nxt, value.rcv_nxt,
                               {}));

        abort_locked(value);
    }

    void tcp_protocol::abort_locked(connection& value) {
        core::detail::disarm_timer(&value);

        value.timer_armed     = false;
        value.persisting      = false;
        value.keepalive_armed = false;
        value.ack_timer_armed = false;
        value.delayed_ack     = false;

        notify(value, event_closed);

        value.state = connection_state::closed;
        value.used  = false;
    }

    void tcp_protocol::retain(connection& value) {
        state_scope scope(*this);

        ++value.refs;
    }

    void tcp_protocol::release(connection& value) {
        state_scope scope(*this);

        if (value.refs != 0)
            --value.refs;
    }

    void tcp_protocol::retransmit_trampoline(void* context) {
        auto* value = static_cast<connection*>(context);

        if (value != nullptr && value->owner != nullptr)
            value->owner->retransmit(*value);
    }

    u32 tcp_protocol::segment_advance(const connection::unacked_segment& value) {
        u32 advance = value.length;

        if ((value.flags & flag_syn) != 0)
            ++advance;

        if ((value.flags & flag_fin) != 0)
            ++advance;

        return advance;
    }

    void tcp_protocol::retransmit(connection& value) {
        state_scope scope(*this);

        if (!value.used || value.state == connection_state::closed ||
            value.state == connection_state::time_wait)
            return;

        connection::unacked_segment* oldest = nullptr;

        // A timeout may indicate that the receiver reneged on its SACK
        // information, so start over and always retransmit the left edge.
        for (connection::unacked_segment& segment : value.unacked) {
            segment.sacked = false;
        }

        value.sacked_bytes = 0;

        for (connection::unacked_segment& segment : value.unacked) {
            if (!segment.used)
                continue;

            oldest = &segment;

            break;
        }

        if (oldest == nullptr) {
            value.timer_armed = false;

            return;
        }

        if (value.retries >= connection::max_retries) {
            abort_locked(value);

            return;
        }

        ++value.retries;

        value.mtu_successes = 0;

        // Two consecutive timeouts at the same size look like a black hole:
        // step down so the split retransmission fits the real path.
        if ((value.retries % 2) == 0 && value.peer_mss > connection::min_mss) {
            u32 reduced = value.peer_mss / 2;

            if (reduced < connection::min_mss)
                reduced = connection::min_mss;

            value.peer_mss = static_cast<u16>(reduced);

            const u32 ceiling = connection::unacked_limit * value.peer_mss;

            if (value.cwnd > ceiling)
                value.cwnd = ceiling;
        }

        if ((oldest->flags & flag_syn) != 0)
            value.syn_retransmitted = true;

        // RFC 5681, 3.1: a timeout collapses the congestion window to the
        // loss window and marks the current flight as lost.
        const u32 flight = flight_size(value);

        value.ssthresh    = max_u32(flight / 2, static_cast<u32>(2) * value.peer_mss);
        value.cwnd        = value.peer_mss;
        value.in_recovery = false;
        value.dup_acks    = 0;

        // Karn's algorithm: a retransmitted segment invalidates the pending
        // RTT measurement.
        value.rtt_pending = false;

        oldest->retransmitted = true;

        transmit_queued(value, *oldest);

        value.rto_ticks = value.rto_ticks < connection::max_rto_ticks / 2
                              ? value.rto_ticks * 2
                              : connection::max_rto_ticks;

        restart_timer(value);
    }

    namespace {
        /// Read-path diagnostic for #1143 (aio detached OP_READ never
        /// completes).  Records every park/wake/consume of a wait that asks
        /// for data, together with the data-notify serial, so a wake can be
        /// told apart from a timeout or a spurious resume.  `conn` is the
        /// connection address - the socket layer is where the fd lives, the
        /// connection does not know it.  The completion state inside
        /// wait_queue is private; the reported mask is its observable
        /// outcome.  Capped so a long boot cannot flood the console.
        constexpr u32 read_diag_limit = 800;
        u32           read_diag_count;
        u32           data_notify_serial;

        void read_diag(const char* what, const connection& value, u32 request,
                       u32 reported, u64 generation) {
            if (read_diag_count >= read_diag_limit)
                return;

            ++read_diag_count;

            astia::log::info(
                "TCPDIAG %s conn=%x q=%x req=0x%x rep=0x%x gen=%u notify=%u waiters=%u",
                what, &value, &value.waiters, request, reported,
                static_cast<u32>(generation), data_notify_serial,
                value.waiters.waiters());
        }

        /// Diagnostic for #1143: the receive loop's stages, sharing the
        /// marker budget with read_diag.
        void recv_diag(const char* what, const connection& value, i64 result) {
            if (read_diag_count >= read_diag_limit)
                return;

            ++read_diag_count;

            astia::log::info("TCPDIAG %s conn=%x res=%d", what, &value,
                             static_cast<i32>(result));
        }
    } // namespace

    void tcp_protocol::notify(connection& value, u32 events) {
        if ((events & event_data) != 0)
            ++data_notify_serial;

        void (*const ready)(void*) = value.ready_notifier;
        void* const ready_context  = value.ready_context;

        {
            core::spinlock_guard guard(value.wait_lock);

            value.events |= events;
        }

        // With no waiter there is nothing to resume: bumping the generation
        // inline still closes the check-then-wait window without touching the
        // connection's refcount.  With waiters, queue the connection once and
        // let state_scope deliver the wake after the state lock is dropped
        // (a resumed waiter may re-enter the protocol).
        if (value.waiters.waiters() == 0) {
            value.waiters.wake();
        }
        else if (!value.wake_queued) {
            value.wake_queued = true;
            value.wake_next   = _wake_head;
            _wake_head        = &value;

            ++value.refs;
        }

        // A socket's poll()/select() parks a POLL_ADD operation that only this
        // callback can resume: without it data sits in the receive buffer,
        // acknowledged on the wire but never reported readable.  Report every
        // transition; the readiness layer re-tests poll() and re-parks when the
        // event the caller asked for is still missing.
        if (ready != nullptr)
            ready(ready_context);
    }

    void tcp_protocol::deliver_wakes(connection* list) {
        for (connection* cursor = list; cursor != nullptr; cursor = cursor->wake_next) {
            cursor->waiters.wake();
        }

        if (list == nullptr)
            return;

        arch::interrupt_spinlock_guard guard(_state_lock);

        for (connection* cursor = list; cursor != nullptr; cursor = cursor->wake_next) {
            cursor->wake_next = nullptr;

            if (cursor->refs != 0)
                --cursor->refs;
        }
    }

    core::task<i64> tcp_protocol::wait(connection& value, u32 events,
                                       core::cltoken token) {
        while (true) {
            if (token.canceled())
                co_return -ECANCELED;

            const u64 generation = value.waiters.generation();
            u32       consumed   = 0;

            {
                core::spinlock_guard guard(value.wait_lock);

                if ((value.events & events) != 0) {
                    consumed = value.events & events;
                    value.events &= ~events;
                }
            }

            if (consumed != 0) {
                if ((events & event_data) != 0)
                    read_diag("consume", value, events, consumed, generation);

                co_return 0;
            }

            if ((events & event_data) != 0)
                read_diag("park", value, events, 0, generation);

            const auto result = co_await value.waiters.wait(events, generation, token);
            if (!result)
                co_return -ECANCELED;

            if ((events & event_data) != 0)
                read_diag("wake", value, events, result.value,
                          value.waiters.generation());
        }
    }

    core::task<i64> connection::wait_established(core::cltoken token) {
        if (owner == nullptr)
            co_return -ENODEV;

        while (true) {
            const connection_state current = owner->state_of(*this);

            if (current == connection_state::established)
                co_return 0;

            if (current == connection_state::closed ||
                current == connection_state::listen)
                co_return -ECONNRESET;

            const auto result = co_await owner->wait(
                *this, tcp_protocol::event_established | tcp_protocol::event_closed,
                token);

            if (!result.has_value)
                co_return -ECANCELED;

            if (result.value < 0)
                co_return result.value;
        }
    }

    core::task<i64> connection::send(span<const u8> data, core::cltoken token,
                                     u64 timeout_ns) {
        if (owner == nullptr)
            co_return -ENODEV;

        core::timeout_source timeout(token, timeout_ns);

        u32 offset = 0;

        while (offset < data.size()) {
            if (timeout.token().canceled())
                co_return timeout.expired() ? -EAGAIN : -ECANCELED;

            const i64 sent = owner->try_send(
                *this, span<const u8>(data.data() + offset, data.size() - offset));
            if (sent < 0)
                co_return sent;

            offset += static_cast<u32>(sent);

            if (offset == data.size())
                break;

            const auto waited = co_await owner->wait(
                *this, tcp_protocol::event_window | tcp_protocol::event_closed,
                timeout.token());

            if (!waited.has_value)
                co_return timeout.expired() ? -EAGAIN : -ECANCELED;

            if (waited.value < 0)
                co_return timeout.expired() ? -EAGAIN : waited.value;
        }

        co_return static_cast<i64>(offset);
    }

    core::task<i64> connection::receive(span<u8> data, core::cltoken token,
                                        u64 timeout_ns) {
        if (owner == nullptr)
            co_return -ENODEV;

        recv_diag("recv-enter", *this, static_cast<i64>(data.size()));

        core::timeout_source timeout(token, timeout_ns);

        while (true) {
            const i64 result = owner->try_receive(*this, data);

            if (result != -EAGAIN) {
                recv_diag("recv-done", *this, result);

                co_return result;
            }

            recv_diag("recv-eagain", *this, 0);

            const connection_state current = owner->state_of(*this);

            if (current == connection_state::closed ||
                current == connection_state::close_wait)
                co_return 0;

            recv_diag("recv-park", *this, 0);

            const auto waited = co_await owner->wait(
                *this, tcp_protocol::event_data | tcp_protocol::event_closed,
                timeout.token());

            recv_diag("recv-waited", *this,
                      waited.has_value ? static_cast<i64>(waited.value) : -1);

            if (!waited.has_value)
                co_return timeout.expired() ? -EAGAIN : -ECANCELED;

            if (waited.value < 0)
                co_return timeout.expired() ? -EAGAIN : waited.value;
        }
    }

    core::task<i64> connection::peek(span<u8> data, core::cltoken token, u64 timeout_ns) {
        if (owner == nullptr)
            co_return -ENODEV;

        core::timeout_source timeout(token, timeout_ns);

        while (true) {
            const i64 result = owner->try_peek(*this, data);

            if (result != -EAGAIN)
                co_return result;

            const connection_state current = owner->state_of(*this);

            if (current == connection_state::closed ||
                current == connection_state::close_wait)
                co_return 0;

            const auto waited = co_await owner->wait(
                *this, tcp_protocol::event_data | tcp_protocol::event_closed,
                timeout.token());

            if (!waited.has_value)
                co_return timeout.expired() ? -EAGAIN : -ECANCELED;

            if (waited.value < 0)
                co_return timeout.expired() ? -EAGAIN : waited.value;
        }
    }

    core::task<connection*> connection::accept(core::cltoken token) {
        if (owner == nullptr || owner->state_of(*this) != connection_state::listen)
            co_return nullptr;

        while (true) {
            connection* value = owner->accept(*this);
            if (value != nullptr)
                co_return value;

            const auto waited = co_await owner->wait(
                *this, tcp_protocol::event_child | tcp_protocol::event_closed, token);

            if (!waited.has_value || waited.value < 0)
                co_return nullptr;
        }
    }

    core::task<error_t> tcp_protocol::send_segment(connection& value, u16 flags, u32 seq,
                                                   u32 ack, span<const u8> payload,
                                                   bool track) {
        struct storage_guard {
            u8* data = nullptr;

            ~storage_guard() {
                delete[] data;
            }
        } storage{new (std::nothrow) u8[net::datagram_capacity]};

        if (storage.data == nullptr)
            co_return error_t::enomem;

        net::link_lease egress = net::resolve_link(value.egress);
        if (!egress)
            co_return error_t::enodev;

#ifdef ASTIA_HOST_TEST
        if (test_hooks::fail_next) {
            test_hooks::fail_next = false;

            co_return error_t::enomem;
        }
#endif

        if ((flags & flag_ack) != 0) {
            value.delayed_ack = false;

            if (value.ack_timer_armed) {
                core::detail::disarm_timer(&value);

                value.timer_armed     = false;
                value.ack_timer_armed = false;
            }
        }

        u16 effective_flags = flags;

        if (value.ecn_cwr && !payload.empty() && (flags & (flag_syn | flag_rst)) == 0) {
            effective_flags |= flag_cwr;

            value.ecn_cwr = false;
        }

        net::packet_builder builder(storage.data, net::datagram_capacity);

        u8* payload_bytes = builder.prepend(payload.size());
        if (payload_bytes == nullptr)
            co_return error_t::e2big;

        for (usz index = 0; index < payload.size(); ++index) {
            payload_bytes[index] = payload.data()[index];
        }

        u8        option_storage[40]{};
        const u32 option_length = build_options(value, flags, option_storage);

        u8* options_bytes = nullptr;

        if (option_length != 0) {
            options_bytes = builder.prepend(option_length);
            if (options_bytes == nullptr)
                co_return error_t::e2big;

            for (u32 index = 0; index < option_length; ++index) {
                options_bytes[index] = option_storage[index];
            }
        }

        u8* header_bytes = builder.prepend(sizeof(tcp_header));
        if (header_bytes == nullptr)
            co_return error_t::e2big;

        auto* header = reinterpret_cast<tcp_header*>(header_bytes);

        *header                  = {};
        header->source_port      = value.local.port.value();
        header->destination_port = value.remote.port.value();
        header->sequence         = seq;
        header->acknowledgement  = ack;
        header->data_offset_flags =
            static_cast<u16>(((sizeof(tcp_header) + option_length) / 4) << 12);

        header->set_flags(effective_flags);

        const u32 space = value.rx_space();
        u32 advertised  = value.ws_enabled ? space >> connection::window_shift : space;

        if (advertised > 65535)
            advertised = 65535;

        header->window         = static_cast<u16>(advertised);
        header->checksum_value = 0;
        header->urgent         = 0;

        value.advertised_window = space;

        const auto pseudo = pseudo_for(value.source, value.destination,
                                       static_cast<u16>(builder.length()));

        header->checksum_value = tcp::checksum(pseudo, builder.data());

        net::protocol_tx request{};

        request.egress           = value.egress;
        request.link_destination = value.link_destination;
        request.source           = value.source;
        request.destination      = value.destination;
        request.upper            = net::protocol_id::tcp;
        request.builder          = &builder;

        if (value.ecn_enabled && !payload.empty() &&
            (effective_flags & (flag_syn | flag_rst)) == 0)
            request.traffic_class = 1; // ECT(0)

        const error_t transmitted = co_await net::tx(net::protocol_id::ipv4, request);

        if (transmitted != error_t::enone)
            co_return transmitted;

        if (track && ((flags & (flag_syn | flag_fin)) != 0 || !payload.empty())) {
            const u64 now = arch::timer_ticks();

            for (connection::unacked_segment& segment : value.unacked) {
                if (segment.used)
                    continue;

                segment.used          = true;
                segment.seq           = seq;
                segment.flags         = effective_flags;
                segment.length        = static_cast<u16>(payload.size());
                segment.sent_at       = now;
                segment.retransmitted = false;
                segment.sacked        = false;
                segment.recovery_sent = false;

                for (usz index = 0; index < payload.size(); ++index) {
                    segment.data[index] = payload.data()[index];
                }

                break;
            }

            // RFC 6298, section 3: one RTT measurement is outstanding at a
            // time; Karn's algorithm discards it after a retransmission.
            // With timestamps every ACK carries its own sample.
            if (!value.ts_enabled && !payload.empty() && !value.rtt_pending) {
                value.rtt_pending = true;
                value.rtt_seq     = seq + static_cast<u32>(payload.size());
                value.rtt_sent_at = now;
            }

            if (!value.timer_armed && core::detail::arm_timer_callback(
                                          &value, retransmit_trampoline,
                                          milliseconds_to_nanoseconds(value.rto_ticks)))
                value.timer_armed = true;
        }

        co_return error_t::enone;
    }
} // namespace astia::tcp
