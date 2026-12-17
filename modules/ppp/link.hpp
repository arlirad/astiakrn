#pragma once

#include <astia/net/link.hpp>
#include <astia/net/protocol.hpp>

#include "hdlc.hpp"
#include "protocol.hpp"

namespace astia::ppp {
    /// A PPP link over a full-duplex byte stream (a serial port).
    ///
    /// Egress goes through the same layering as Ethernet: the IPv4 protocol
    /// hands this link a datagram and the link frames it with the matching
    /// PPP protocol field.  Ingress decodes HDLC frames and dispatches the
    /// payload through `net::rx`, so IPv4 arrives at the registered protocol
    /// exactly as it does from an Ethernet link.  Link control protocols
    /// (LCP, IPCP, ...) are handed to the optional control callback.
    class link final : public net::link {
        public:
        /// Write bytes to the serial device.  Returns the error_t code.
        using transmit_fn = astia::error_t (*)(void* context, span<const u8> data);
        /// A frame with a link-control protocol.
        using control_fn = void (*)(void* context, u16 protocol,
                                    span<const u8> information);

        link();

        void set_transmit(transmit_fn value, void* context) {
            _transmit         = value;
            _transmit_context = context;
        }

        void set_control(control_fn value, void* context) {
            _control         = value;
            _control_context = context;
        }

        /// The negotiated maximum receive unit for the information field.
        void set_mru(usz value) {
            _mru = value == 0 || value > default_mru ? default_mru : value;
        }

        usz mru() const {
            return _mru;
        }

        net::link_kind kind() const override {
            return net::link_kind::point_to_point;
        }

        net::hardware_type hardware() const override {
            return net::hardware_type::unspecified;
        }

        const net::address& local_address() const override {
            return _local;
        }

        net::mtu maximum_transfer_unit() const override {
            return net::mtu{static_cast<u16>(_mru)};
        }

        void set_receive_accm(u32 value) {
            _decoder.set_receive_accm(value);
        }

        void set_send_accm(u32 value) {
            _decoder.set_send_accm(value);
        }

        /// Frame and write one packet synchronously.  The control protocols
        /// run inside the negotiation coroutine and cannot await the link.
        error_t transmit(u16 protocol, span<const u8> payload);

        core::task<void> send(const net::address& dst, net::protocol_id protocol,
                              span<const u8> payload, core::cltoken token) override;

        void rx(net::packet_view packet) override;

        private:
        void dispatch(u16 protocol, span<const u8> information);

        net::address _local{};
        decoder      _decoder{};
        transmit_fn  _transmit         = nullptr;
        void*        _transmit_context = nullptr;
        control_fn   _control          = nullptr;
        void*        _control_context  = nullptr;
        usz          _mru              = default_mru;
        u8           _tx[2 * (6 + default_mru) + 2]{};
    };
} // namespace astia::ppp
