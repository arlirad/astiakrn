#pragma once

#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/timer.hpp>
#include <astia/core/completion.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/task.hpp>
#include <astia/core/wait_queue.hpp>
#include <astia/net/address.hpp>
#include <astia/net/link.hpp>
#include <astia/net/protocol.hpp>

#include "../headers/tcp.hpp"

namespace astia::tcp {
    /// The module's time constants are milliseconds (RFC 6298's 1 s initial
    /// RTO, 60 s TIME-WAIT, ...).  The core timer consumes nanoseconds, so
    /// convert directly instead of treating a millisecond as one platform
    /// tick: the ARMv7 timer runs at MHz.
    inline u64 milliseconds_to_nanoseconds(u64 milliseconds) {
        return milliseconds * 1'000'000;
    }

    /// Platform ticks back to the module's millisecond unit (RTT samples).
    inline u64 ticks_to_milliseconds(u64 ticks) {
        const u32 hz = astia::arch::timer_hz();

        return hz == 0 ? 0 : (ticks * 1000) / hz;
    }

    /// The syncookie epoch advances once a minute.  A missing timer
    /// frequency falls back to the documented 1 kHz default instead of
    /// pinning the epoch at zero.
    inline u64 cookie_epoch(u64 ticks) {
        const u32 hz               = astia::arch::timer_hz();
        const u64 ticks_per_minute = 60ull * (hz == 0 ? 1000u : hz);

        return ticks / ticks_per_minute;
    }

#ifdef ASTIA_HOST_TEST
    namespace test_hooks {
        /// Make the next segment transmission fail before it is queued.
        void fail_next_transmit();
    } // namespace test_hooks
#endif

    class tcp_protocol;

    /// One TCP endpoint address.  The host must be a four-byte INET address.
    struct endpoint {
        net::address host{};
        net::port    port{};

        bool valid() const {
            return port.value() != 0 && host.family == net::address_family::inet &&
                   host.length == 4;
        }
    };

    /// Resolved path for one segment.  Routing and neighbour discovery stay
    /// outside TCP, exactly like the UDP transport.
    struct route {
        net::link_ref egress{};
        net::address  link_destination{};
        net::address  source{};
        net::address  destination{};
    };

    enum class connection_state : u8 {
        closed,
        listen,
        syn_sent,
        syn_received,
        established,
        fin_wait_1,
        fin_wait_2,
        close_wait,
        closing,
        last_ack,
        time_wait,
    };

    /// One TCB.  The fixed receive buffer keeps RX context allocation-free;
    /// a full buffer drops the segment and advertises a zero window.
    struct connection {
        static constexpr u32 rx_capacity = 128_kib;

        /// Our window-scale shift: the 16-bit field is multiplied by 2 when
        /// the peer negotiates scaling.
        static constexpr u8 window_shift = 1;

        /// MSL is taken as 30 s (RFC 9293 allows an engineering choice), so an
        /// active closer lingers for 2xMSL = 60 s in TIME-WAIT.
        static constexpr u64 time_wait_ticks       = 60 * 1000;
        static constexpr u64 initial_rto_ticks     = 1000;
        static constexpr u64 min_rto_ticks         = 1000;
        static constexpr u64 max_rto_ticks         = 60 * 1000;
        static constexpr u64 initial_persist_ticks = 1000;
        static constexpr u64 max_persist_ticks     = 60 * 1000;
        static constexpr u8  default_backlog       = 8;

        connection_state state = connection_state::closed;
        endpoint         local{};
        endpoint         remote{};

        /// SO_REUSEADDR of the socket that created (or parented) this TCB.
        /// A new binding may share the port with a non-listening TCB only
        /// when both sides carry it.
        bool reuse_address = false;

        net::link_ref egress{};
        net::address  link_destination{};
        net::address  source{};
        net::address  destination{};

        u32 snd_una     = 0;
        u32 snd_nxt     = 0;
        u32 rcv_nxt     = 0;
        u16 window      = 4096;
        u32 peer_window = 4096;
        u16 peer_mss    = 536;
        u16 max_mss     = 536;

        /// Path-MTU recovery: collapse after repeated timeouts, then probe
        /// back up toward `max_mss` after a run of successful ACKs.
        static constexpr u16 min_mss        = 216;
        static constexpr u16 mss_probe_step = 100;
        static constexpr u8  mss_probe_acks = 8;

        u8 mtu_successes = 0;

        /// Congestion state (RFC 5681).  `cwnd` and `ssthresh` are byte
        /// counts; `dup_acks` counts consecutive duplicate ACKs and
        /// `recovery_point` is SND.NXT when fast recovery started.
        u32  cwnd             = 0;
        u32  ssthresh         = 65535;
        u16  dup_acks         = 0;
        u16  last_peer_window = 4096;
        bool in_recovery      = false;
        u32  recovery_point   = 0;

        /// RTT estimator (RFC 6298) and one outstanding measurement at a time
        /// (Karn's algorithm: retransmitted segments are never sampled).
        u64  srtt_ticks        = 0;
        u64  rttvar_ticks      = 0;
        u64  rtt_sent_at       = 0;
        u32  rtt_seq           = 0;
        bool rtt_valid         = false;
        bool rtt_pending       = false;
        bool syn_retransmitted = false;

        /// Delayed ACK: one pending ACK, flushed on a second segment, a
        /// timer expiry, an out-of-order segment, FIN or a window change.
        static constexpr u64 delayed_ack_ticks = 200;

        bool delayed_ack     = false;
        bool ack_timer_armed = false;

        /// ECN negotiation and congestion response.  `ecn_cwr` asks the next
        /// data segment to carry CWR; `ecn_ce_seen` limits one reduction per
        /// congestion episode.
        bool ecn_enabled = false;
        bool ecn_cwr     = false;
        bool ecn_ce_seen = false;

        /// Passive-open backlog: unaccepted children allowed on a listener.
        u8   backlog  = default_backlog;
        bool accepted = false;

        /// Negotiated extensions.  SACK blocks are generated only when the
        /// peer advertised SACK-permitted; timestamps are used only when
        /// both SYN directions carried the option.
        bool sack_ok         = false;
        bool ts_enabled      = false;
        bool ts_recent_valid = false;
        u32  ts_recent       = 0;
        u32  sack_recent_seq = 0;
        bool sack_recent     = false;

        /// Bytes known to have reached the peer via SACK but not yet
        /// cumulatively acknowledged; excluded from the cwnd pipe estimate.
        u32 sacked_bytes = 0;

        /// Window scaling (RFC 7323, section 2): negotiated in the handshake;
        /// `snd_wscale` is the peer's shift applied to its advertised window.
        bool ws_enabled = false;
        u8   snd_wscale = 0;

        bool used = false;
        /// Index of the listening TCB that owns this child, or no_parent.
        static constexpr u16 no_parent = 0xffff;

        u16                    parent            = no_parent;
        u32                    refs              = 0;
        u8*                    rx_buffer         = nullptr;
        u32                    rx_head           = 0;
        u32                    rx_tail           = 0;
        u32                    rx_count          = 0;
        u32                    advertised_window = 4096;
        mutable core::spinlock rx_lock{};

        /// Blocked senders, receivers and connect/accept waits.
        core::wait_queue waiters{};

        /// Deferred wake delivery: the state lock is held when an event is
        /// recorded, so the connection is queued and woken after it drops.
        connection* wake_next   = nullptr;
        bool        wake_queued = false;

        static constexpr u16 retransmit_capacity = 1500;
        static constexpr u32 unacked_limit       = 8;
        static constexpr u32 pending_limit       = 8;

        struct unacked_segment {
            bool used          = false;
            bool retransmitted = false;
            bool sacked        = false;
            bool recovery_sent = false;
            u32  seq           = 0;
            u16  length        = 0;
            u16  flags         = 0;
            u64  sent_at       = 0;
            u8   data[retransmit_capacity]{};
        };

        unacked_segment unacked[unacked_limit]{};

        struct pending_segment {
            bool used   = false;
            u32  seq    = 0;
            u16  length = 0;
            u8   data[retransmit_capacity]{};
        };

        pending_segment     pending[pending_limit]{};
        static constexpr u8 max_retries = 5;

        u8   retries     = 0;
        u64  rto_ticks   = initial_rto_ticks;
        bool timer_armed = false;

        /// Persist timer: a zero peer window with no data in flight is probed
        /// with an out-of-window ACK until the window opens again.
        u64  persist_ticks = initial_persist_ticks;
        bool persisting    = false;

        /// Keepalive (SO_KEEPALIVE): idle probes after the configured idle
        /// period, giving up after `keepalive_count` unanswered probes.
        bool keepalive_enabled        = false;
        bool keepalive_armed          = false;
        u32  keepalive_idle_ticks     = 7200 * 1000;
        u32  keepalive_interval_ticks = 75 * 1000;
        u8   keepalive_count          = 9;
        u8   keepalive_probes         = 0;

        u32 buffered() const {
            arch::interrupt_spinlock_guard guard(rx_lock);

            return rx_count;
        }

        u32 rx_space() const {
            arch::interrupt_spinlock_guard guard(rx_lock);

            return rx_count < rx_capacity ? rx_capacity - rx_count : 0;
        }

        core::task<i64> wait_established(core::cltoken token = {});
        core::task<i64> send(span<const u8> data, core::cltoken token = {},
                             u64 timeout_ns = 0);
        core::task<i64> receive(span<u8> data, core::cltoken token = {},
                                u64 timeout_ns = 0);
        /// Copy buffered bytes without consuming them (MSG_PEEK).
        core::task<i64> peek(span<u8> data, core::cltoken token = {}, u64 timeout_ns = 0);
        core::task<connection*> accept(core::cltoken token = {});

        tcp_protocol*  owner  = nullptr;
        u32            events = 0;
        core::spinlock wait_lock{};

        /// Kernel readiness wake-up installed by the fs adapter.  The module
        /// must not depend on kernel internals, so the adapter supplies a
        /// plain callback and opaque context.
        void (*ready_notifier)(void*) = nullptr;
        void* ready_context           = nullptr;
    };

    /// Registered as `net::protocol_id::tcp`.  The first implementation is a
    /// single-thread, fixed-table state machine: handshake, in-order data,
    /// ACK and FIN.  Retransmission and out-of-order reassembly are separate.
    class tcp_protocol final : public net::protocol {
        public:
        tcp_protocol();

        static constexpr u16 max_connections = 32;
        static constexpr u16 mss             = 1400;

        static constexpr u32 event_established = 1u << 0;
        static constexpr u32 event_data        = 1u << 1;
        static constexpr u32 event_closed      = 1u << 2;
        static constexpr u32 event_child       = 1u << 3;
        static constexpr u32 event_window      = 1u << 4;

        net::protocol_id id() const override;

        void receive(const net::protocol_packet& packet) override;

        /// ICMP frag-needed feedback: shrink the path MSS for matching
        /// connections so new segments and retransmissions fit.
        void path_mtu(const net::address& source, const net::address& destination,
                      u16 mtu) override;

        /// Register a passive opener on `local` (port must be non-zero).
        /// `backlog` caps unaccepted children; zero is rounded up to one.
        /// `reuse_address` is the socket's SO_REUSEADDR; `self` is the
        /// caller's own listener, if it is already listening, so a repeated
        /// listen() updates the backlog instead of conflicting with itself.
        connection* listen(endpoint local, u32 backlog = connection::default_backlog,
                           bool reuse_address = false, connection* self = nullptr);

        /// Allocate a TCB and send SYN.  The caller supplies the resolved
        /// egress path because routing/ARP live outside TCP.
        connection* connect(endpoint local, endpoint remote, route path,
                            bool reuse_address = false);

        /// Whether a socket binding `local` would conflict with an existing
        /// TCB, following the SO_REUSEADDR rules: the port may be shared
        /// with a non-listening TCB only when both sides set the option, and
        /// a listening socket owns its port.
        bool port_in_use(const endpoint& local, bool reuse_address) const;

        /// First established child of `listener`, or nullptr.
        connection* accept(connection& listener);

#ifdef ASTIA_HOST_TEST
        /// The accept queue refuses half-open children, but host tests
        /// still need the TCB they created to finish the handshake.
        connection* child_for_test(connection& listener) {
            const u16 parent = static_cast<u16>(&listener - _connections);

            for (connection& value : _connections) {
                if (value.used && value.parent == parent && !value.accepted)
                    return &value;
            }

            return nullptr;
        }
#endif

        /// Queue one in-order data segment (no retransmission yet).
        i64 try_send(connection& value, span<const u8> data);

        /// Pop received bytes; -EAGAIN when the receive buffer is empty.
        i64 try_receive(connection& value, span<u8> data);

        /// Copy received bytes without popping them; -EAGAIN when empty.
        i64 try_peek(connection& value, span<u8> data);

        void close(connection& value);

        void abort(connection& value);

        /// Abortive close: send RST when the peer can still receive it, then
        /// release the TCB without the graceful FIN exchange.
        void reset(connection& value);

        /// The device behind `egress` disappeared.  Abort every TCB using it
        /// without attempting to transmit, so waiters observe the loss.
        void link_down(const net::link_ref& egress);

        private:
        /// `abort` variant for callers that already hold the protocol lock.
        void abort_locked(connection& value);

        public:
        /// Configure keepalive for one connection.  Times are in timer ticks;
        /// zero is rounded up to one.
        void configure_keepalive(connection& value, bool enabled, u32 idle_ticks,
                                 u32 interval_ticks, u8 count);

        /// Keep a closed TCB slot from being recycled while a socket still
        /// holds its address.  `release` is the matching drop; the slot stays
        /// reserved until both `used` is false and `refs` reaches zero.
        void retain(connection& value);
        void release(connection& value);

        void retransmit(connection& value);

        static u32 segment_advance(const connection::unacked_segment& value);

        u32 connection_count() const;

        /// Read one connection's state under the protocol lock.
        connection_state state_of(connection& value) const;

        /// Whether a passive-open child is ready to be accepted right now.
        /// Level-triggered readiness for a listener: the event latch a wake
        /// sets is not consumed by accept(), so poll() must ask the queue,
        /// not the latch, or it reports readable forever.
        bool acceptable(connection& listener) const;

        /// Await one of `events` on `value`; consumes the matching bit.
        core::task<i64> wait(connection& value, u32 events, core::cltoken token = {});

        /// Record an event and wake waiters.
        void notify(connection& value, u32 events);
        /// Wake the queued connections after the state lock is dropped.
        void deliver_wakes(connection* list);

        private:
        connection* allocate();
        connection* find_exact(const endpoint& local, const endpoint& remote);
        connection* find_listener(const endpoint& local);

        bool port_in_use_locked(const endpoint& local, bool reuse_address) const;

        void handle(connection& value, const net::protocol_packet& packet,
                    const tcp_header& header, net::packet_view payload);

        void reset_unknown(const net::protocol_packet& packet, const tcp_header& header);

        u32 queue(connection& value, net::packet_view payload);
        i64 pop(connection& value, span<u8> data);

        bool store_pending(connection& value, u32 seq, net::packet_view payload);
        void drain_pending(connection& value);

        u32  unaccepted_children(const connection& listener) const;
        void enter_time_wait(connection& value);
        void expire_time_wait(connection& value);
        void restart_timer(connection& value);
        void start_persist(connection& value);
        void stop_persist(connection& value);
        void persist(connection& value);

        bool arm_delayed_ack(connection& value);
        void flush_delayed_ack(connection& value);
        void delayed_ack_fire(connection& value);

        void restart_keepalive(connection& value);
        void touch_keepalive(connection& value);
        void stop_keepalive(connection& value);
        void keepalive(connection& value);
        void sample_rtt(connection& value, u64 sample);
        void fast_retransmit(connection& value);
        void retransmit_hole(connection& value);
        void transmit_queued(connection& value, connection::unacked_segment& segment);
        u32  flight_size(const connection& value) const;

        /// Recycle a TIME_WAIT TCB when the fixed table is exhausted.
        bool evict();

        /// Randomised initial sequence number (RFC 9293, 3.4.1).
        u32 next_isn();

        /// Stateless SYN-cookie value.  Low bits carry negotiation flags so
        /// the final ACK can restore TS/SACK/window-scale/ECN state.
        u32 cookie(const endpoint& local, const endpoint& remote, u8 epoch,
                   u8 flags) const;

        bool accept_cookie(const endpoint& local, const endpoint& remote,
                           u32 value) const;

        /// Encode MSS/SACK-permitted/timestamps/SACK options.  Returns the
        /// option length in bytes (already padded to a multiple of four).
        u32 build_options(const connection& value, u16 flags, u8* out) const;

        /// Collect coalesced SACK blocks as (left,right) pairs.
        u8 sack_blocks(const connection& value, u32* out, u8 limit) const;

        /// Mark retransmission entries wholly covered by SACK blocks.
        void apply_sack(connection& value, const u32* blocks, u8 count);

        /// Recompute how many unacknowledged bytes are SACKed.
        void refresh_sacked_bytes(connection& value);

        /// Build and transmit one segment.  Returns enone only when the
        /// segment was accepted by the egress path; callers must not count a
        /// failed segment as sent or tracked.
        core::task<error_t> send_segment(connection& value, u16 flags, u32 seq, u32 ack,
                                         span<const u8> payload, bool track = true);

        static void retransmit_trampoline(void* context);
        static void time_wait_trampoline(void* context);
        static void persist_trampoline(void* context);
        static void keepalive_trampoline(void* context);
        static void delayed_ack_trampoline(void* context);

        friend struct state_scope;

        /// Serialises every TCB/table mutation.  RX, timer callbacks and
        /// task-side socket operations all take it; egress submission must
        /// stay synchronous, which the current link stack guarantees.
        mutable core::spinlock _state_lock;
        connection*            _wake_head = nullptr;

        connection _connections[max_connections]{};
        u32        _isn_state     = 0;
        u32        _cookie_secret = 0;
    };
} // namespace astia::tcp
