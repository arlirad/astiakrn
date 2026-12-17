#pragma once

#include <astia/core/cancellation.hpp>
#include <astia/core/task.hpp>
#include <astia/core/wait_queue.hpp>

#include "control.hpp"
#include "link.hpp"
#include "serial.hpp"

namespace astia::ppp {
    /// One PPP interface over a byte-stream link: owns the link, drives LCP
    /// and IPCP and exposes the negotiated addresses.
    ///
    /// `receive()` (from the link's control dispatch) and `tick()` (from the
    /// owner's timer) only queue work and wake the bring-up coroutine, which
    /// does the protocol exchange.
    class device final : public control_owner {
        public:
        static constexpr u32 event_control = 1u << 0;

        /// Retransmission interval when the port is silent.
        static constexpr u64 default_tick_nanoseconds = 1000000000;

        explicit device(link& value);

        device(const device&)            = delete;
        device& operator=(const device&) = delete;

        /// Negotiate LCP and then IPCP.  True once IPCP is open and the link
        /// carries an address; false when the token is cancelled or a
        /// protocol gives up.  Parks on the event wait queue.
        core::task<bool> bring_up(core::cltoken token);

        /// Drive one session over `port`: read bytes, dispatch frames and run
        /// the control protocols, ticking after `tick_nanoseconds` of
        /// silence.  Same result contract as bring_up.
        core::task<bool> run(serial& port, core::cltoken token,
                             u64 tick_nanoseconds = default_tick_nanoseconds);

        /// Feed one control frame from the peer.
        void receive(u16 protocol, span<const u8> packet);

        /// Retransmission timer.
        void tick();

        /// Terminate the exchange.
        void shutdown();

        u32 local_address() const {
            return _ipcp.local_address();
        }

        u32 peer_address() const {
            return _ipcp.peer_address();
        }

        u32 primary_dns() const {
            return _ipcp.primary_dns();
        }

        u32 secondary_dns() const {
            return _ipcp.secondary_dns();
        }

        lcp& link_control() {
            return _lcp;
        }

        ipcp& internet_control() {
            return _ipcp;
        }

        // control_owner:
        void control_transmit(u16 protocol, span<const u8> packet) override;
        void control_opened(u16 protocol) override;
        void control_closed(u16 protocol) override;

        private:
        static constexpr u32 queue_depth = 8;

        enum class progress : u8 {
            waiting,
            opened,
            failed,
        };

        /// Drain queued control frames, advance the protocols and (when the
        /// timer fired) retransmit.
        progress step(bool timeout);

        /// Assign the negotiated address to the link.
        void publish_address();

        struct queued_packet {
            u16 protocol = 0;
            u16 length   = 0;
            u8  data[max_options_bytes + control_header_bytes]{};
        };

        static void on_control(void* context, u16 protocol, span<const u8> information);

        void push(u16 protocol, span<const u8> packet);
        bool pop(queued_packet& out);

        link& _link;
        lcp   _lcp;
        ipcp  _ipcp;

        core::wait_queue _waiters{};
        queued_packet    _queue[queue_depth]{};
        u32              _head         = 0;
        u32              _count        = 0;
        bool             _ipcp_started = false;
    };
} // namespace astia::ppp
