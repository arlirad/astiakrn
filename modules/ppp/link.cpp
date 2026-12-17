#include "link.hpp"

#include <astia/error.hpp>

namespace astia::ppp {
    namespace {
        bool control_protocol(u16 protocol) {
            // LCP, NCP and authentication share the high bits (RFC 1661).
            return (protocol & 0xc000) == 0xc000 || (protocol & 0x8000) == 0x8000;
        }

        bool protocol_field(net::protocol_id id, u16& field) {
            switch (id) {
            case net::protocol_id::ipv4:
                field = protocol_ipv4;

                return true;
            case net::protocol_id::ipv6:
                field = protocol_ipv6;

                return true;
            default:
                return false;
            }
        }
    } // namespace

    link::link() {
        u8 zero[6]{};

        _local = net::address::from_packet(zero, sizeof zero);
    }

    core::task<void> link::send(const net::address&, net::protocol_id protocol,
                                span<const u8> payload, core::cltoken token) {
        if (token.canceled())
            co_return error_t::ecanceled;

        u16 field = 0;

        if (!protocol_field(protocol, field))
            co_return error_t::enosys;

        if (payload.size() > _mru)
            co_return error_t::e2big;

        const encode_result encoded =
            encode(span<u8>(_tx, sizeof _tx), field, payload, _decoder.send_accm());

        if (!encoded.ok)
            co_return error_t::e2big;

        if (_transmit == nullptr)
            co_return error_t::enodev;

        co_return _transmit(_transmit_context, span<const u8>(_tx, encoded.length));
    }

    void link::rx(net::packet_view packet) {
        // Feed the serial bytes through the decoder; a completed frame is
        // dispatched before the next octet can overwrite it.
        u8 chunk[64]{};

        while (packet.remaining() != 0) {
            const u32 amount = packet.remaining() < sizeof chunk
                                   ? packet.remaining()
                                   : static_cast<u32>(sizeof chunk);

            if (!packet.copy_to(chunk, amount))
                return;

            for (u32 index = 0; index < amount; ++index) {
                if (_decoder.feed(chunk[index]))
                    dispatch(_decoder.protocol(), _decoder.information());
            }

            packet.advance(amount);
        }
    }

    void link::dispatch(u16 protocol, span<const u8> information) {
        if (control_protocol(protocol)) {
            if (_control != nullptr)
                _control(_control_context, protocol, information);

            return;
        }

        if (protocol == protocol_ipv4) {
            net::packet_view view{};

            view.first  = information;
            view.length = static_cast<u32>(information.size());

            net::rx(net::protocol_id::ipv4, *this, _local, view);
        }
    }
} // namespace astia::ppp
