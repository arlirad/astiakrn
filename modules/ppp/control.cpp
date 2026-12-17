#include "control.hpp"

namespace astia::ppp {
    namespace {
        u16 load16(const u8* data) {
            return static_cast<u16>((static_cast<u16>(data[0]) << 8) | data[1]);
        }

        u32 load32(const u8* data) {
            return (static_cast<u32>(data[0]) << 24) | (static_cast<u32>(data[1]) << 16) |
                   (static_cast<u32>(data[2]) << 8) | static_cast<u32>(data[3]);
        }

        void store16(u8* data, u16 value) {
            data[0] = static_cast<u8>(value >> 8);
            data[1] = static_cast<u8>(value);
        }

        void store32(u8* data, u32 value) {
            data[0] = static_cast<u8>(value >> 24);
            data[1] = static_cast<u8>(value >> 16);
            data[2] = static_cast<u8>(value >> 8);
            data[3] = static_cast<u8>(value);
        }

        /// Append one option, if it fits.
        bool append_option(u8* out, usz capacity, usz& length, u8 type, u8 option_length,
                           const u8* data = nullptr) {
            if (length + option_length > capacity)
                return false;

            out[length]     = type;
            out[length + 1] = option_length;

            for (usz index = 0; index + 2 < option_length; ++index) {
                out[length + 2 + index] = data != nullptr ? data[index] : 0;
            }

            length += option_length;

            return true;
        }
    } // namespace

    negotiator::negotiator(control_owner& owner, u16 protocol)
        : _owner(owner), _protocol(protocol) {}

    void negotiator::send(code value, u8 identifier, span<const u8> data) {
        if (data.size() + control_header_bytes > max_options_bytes + control_header_bytes)
            return;

        u8 packet[max_options_bytes + control_header_bytes]{};

        const usz length = data.size() + control_header_bytes;

        packet[0] = static_cast<u8>(value);
        packet[1] = identifier;

        store16(packet + 2, static_cast<u16>(length));

        for (usz index = 0; index < data.size(); ++index) {
            packet[control_header_bytes + index] = data.data()[index];
        }

        _owner.control_transmit(_protocol, span<const u8>(packet, length));
    }

    void negotiator::send_request() {
        ++_identifier;

        if (_identifier == 0)
            ++_identifier;

        u8 options[max_options_bytes]{};

        const usz length = build_options(options, sizeof options);

        send(code::configure_request, _identifier, span<const u8>(options, length));
    }

    void negotiator::start() {
        _configure = max_configure;

        send_request();

        _state = state::req_sent;
    }

    void negotiator::stop() {
        if (_state == state::closed)
            return;

        send(code::terminate_request, ++_identifier, span<const u8>());

        close();
    }

    void negotiator::open() {
        if (_state == state::opened)
            return;

        _state = state::opened;

        local_up();
        remote_up();
        _owner.control_opened(_protocol);
    }

    void negotiator::close() {
        const bool was_opened = _state == state::opened;

        _state = state::closed;

        reset();

        if (was_opened)
            _owner.control_closed(_protocol);
    }

    bool negotiator::tick() {
        if (_state != state::req_sent && _state != state::ack_sent &&
            _state != state::ack_rcvd)
            return false;

        if (_configure == 0) {
            close();

            return false;
        }

        --_configure;

        send_request();

        return true;
    }

    void negotiator::receive(span<const u8> packet) {
        if (packet.size() < control_header_bytes)
            return;

        const auto value = static_cast<code>(packet[0]);

        const u8  identifier = packet[1];
        const usz length     = load16(packet.data() + 2);

        if (length < control_header_bytes || length > packet.size())
            return;

        const span<const u8> data(packet.data() + control_header_bytes,
                                  length - control_header_bytes);

        switch (value) {
        case code::configure_request:
            handle_configure_request(identifier, data);

            break;
        case code::configure_ack:
        case code::configure_nak:
        case code::configure_reject:
            handle_configure_reply(value, identifier, data);

            break;
        case code::terminate_request:
            send(code::terminate_ack, identifier, span<const u8>());
            close();

            break;
        case code::terminate_ack:
            close();

            break;
        case code::echo_request:
            if (_state == state::opened)
                send(code::echo_reply, identifier, data);

            break;
        case code::code_reject:
        case code::protocol_reject:
        case code::echo_reply:
        case code::discard_request:
            break;
        default:
            // Unknown code: a Code-Reject names the offending code.
            {
                u8 rejected[control_header_bytes]{};

                rejected[0] = packet[0];
                rejected[1] = identifier;

                store16(rejected + 2, control_header_bytes);

                send(code::code_reject, ++_identifier,
                     span<const u8>(rejected, sizeof rejected));
            }

            break;
        }
    }

    void negotiator::handle_configure_request(u8 identifier, span<const u8> data) {
        u8 ack[max_options_bytes]{};
        u8 nak[max_options_bytes]{};
        u8 reject[max_options_bytes]{};

        usz ack_length    = 0;
        usz nak_length    = 0;
        usz reject_length = 0;

        usz at = 0;

        bool malformed = false;

        while (at < data.size()) {
            if (at + 2 > data.size()) {
                malformed = true;

                break;
            }

            const u8 type   = data[at];
            const u8 length = data[at + 1];

            if (length < 2 || at + length > data.size()) {
                malformed = true;

                break;
            }

            control_option value{};

            value.type   = type;
            value.length = length;

            const usz remaining = static_cast<usz>(length) - 2;
            const usz payload =
                remaining > sizeof value.data ? sizeof value.data : remaining;

            for (usz index = 0; index < payload; ++index) {
                value.data[index] = data[at + 2 + index];
            }

            control_option counter{};

            switch (judge(value, counter)) {
            case option_verdict::accept:
                (void) append_option(ack, sizeof ack, ack_length, type, length,
                                     value.data);

                break;
            case option_verdict::nak:
                (void) append_option(nak, sizeof nak, nak_length, counter.type,
                                     counter.length, counter.data);

                break;
            case option_verdict::reject:
                (void) append_option(reject, sizeof reject, reject_length, type, length,
                                     value.data);

                break;
            }

            at += length;
        }

        if (malformed)
            return;

        if (reject_length != 0) {
            send(code::configure_reject, identifier,
                 span<const u8>(reject, reject_length));

            if (_state == state::ack_rcvd)
                _state = state::req_sent;
        }
        else if (nak_length != 0) {
            send(code::configure_nak, identifier, span<const u8>(nak, nak_length));

            if (_state == state::ack_rcvd)
                _state = state::req_sent;
        }
        else {
            send(code::configure_ack, identifier, span<const u8>(ack, ack_length));

            if (_state == state::ack_rcvd)
                open();
            else if (_state == state::req_sent)
                _state = state::ack_sent;
        }
    }

    void negotiator::handle_configure_reply(code value, u8 identifier,
                                            span<const u8> data) {
        if (identifier != _identifier)
            return;

        if (value == code::configure_ack) {
            if (_state == state::req_sent) {
                _state = state::ack_rcvd;
            }
            else if (_state == state::ack_sent) {
                open();
            }
            else if (_state == state::ack_rcvd) {
                // A duplicate Ack: send a fresh request (RFC 1661 table).
                send_request();

                _state = state::req_sent;
            }

            return;
        }

        // Nak or Reject: revise what we asked for and try again.
        usz at = 0;

        while (at + 2 <= data.size()) {
            control_option option{};

            option.type   = data[at];
            option.length = data[at + 1];

            if (option.length < 2 || at + option.length > data.size())
                break;

            for (usz index = 0; index + 2 < static_cast<usz>(option.length) &&
                                index < sizeof option.data;
                 ++index) {
                option.data[index] = data[at + 2 + index];
            }

            revise(option, value == code::configure_reject);

            at += option.length;
        }

        if (_state == state::req_sent || _state == state::ack_sent ||
            _state == state::ack_rcvd) {
            send_request();

            _state     = state::req_sent;
            _configure = max_configure;
        }
    }

    // ---- LCP ----

    lcp::lcp(control_owner& owner) : negotiator(owner, protocol_lcp) {}

    void lcp::configure(const settings& value) {
        _settings = value;
    }

    usz lcp::build_options(u8* out, usz capacity) {
        usz length = 0;

        u8 value[4]{};

        store16(value, _settings.mru);
        (void) append_option(out, capacity, length, 1, 4, value);

        store32(value, _settings.accm);
        (void) append_option(out, capacity, length, 2, 6, value);

        store32(value, magic());
        (void) append_option(out, capacity, length, 5, 6, value);

        if (_settings.protocol_compression)
            (void) append_option(out, capacity, length, 7, 2);

        if (_settings.address_compression)
            (void) append_option(out, capacity, length, 8, 2);

        return length;
    }

    option_verdict lcp::judge(const control_option& value, control_option& counter) {
        switch (value.type) {
        case 1: { // Maximum-Receive-Unit
            if (value.length != 4)
                return option_verdict::reject;

            const u16 mru = load16(value.data);
            if (mru < 128) {
                counter = {1, 4};

                store16(counter.data, _settings.mru);

                return option_verdict::nak;
            }

            _peer_mru = mru;

            return option_verdict::accept;
        }
        case 2: { // Async-Control-Character-Map
            if (value.length != 6)
                return option_verdict::reject;

            _peer_accm = load32(value.data);

            return option_verdict::accept;
        }
        case 5: { // Magic-Number
            if (value.length != 6)
                return option_verdict::reject;

            const u32 peer_magic = load32(value.data);

            if (peer_magic == magic() && peer_magic != 0) {
                // Loopback: suggest a different number.
                counter = {5, 6};

                store32(counter.data, peer_magic ^ 0x01010101u);

                return option_verdict::nak;
            }

            return option_verdict::accept;
        }
        case 7: // Protocol-Field-Compression
            if (value.length != 2)
                return option_verdict::reject;

            _peer_pfc = true;

            return option_verdict::accept;
        case 8: // Address-and-Control-Field-Compression
            if (value.length != 2)
                return option_verdict::reject;

            _peer_acfc = true;

            return option_verdict::accept;
        default:
            return option_verdict::reject;
        }
    }

    void lcp::revise(const control_option& value, bool rejected) {
        switch (value.type) {
        case 1:
            if (value.length == 4)
                _settings.mru = rejected ? 1500 : load16(value.data);

            break;
        case 2:
            if (value.length == 6)
                _settings.accm = rejected ? 0 : load32(value.data);

            break;
        case 5:
            if (value.length == 6)
                set_magic(load32(value.data) ^ 0x01010101u);

            break;
        case 7:
            _settings.protocol_compression = false;

            break;
        case 8:
            _settings.address_compression = false;

            break;
        default:
            break;
        }
    }

    void lcp::reset() {
        _peer_mru  = 1500;
        _peer_accm = 0xffffffff;
        _peer_acfc = false;
        _peer_pfc  = false;
    }

    // ---- IPCP ----

    ipcp::ipcp(control_owner& owner) : negotiator(owner, protocol_ipcp) {}

    usz ipcp::build_options(u8* out, usz capacity) {
        usz length = 0;

        u8 value[4]{};

        store32(value, _local_address);
        (void) append_option(out, capacity, length, 3, 6, value);

        return length;
    }

    option_verdict ipcp::judge(const control_option& value, control_option& counter) {
        switch (value.type) {
        case 3: { // IP-Address
            if (value.length != 6)
                return option_verdict::reject;

            const u32 address = load32(value.data);
            if (address == 0) {
                counter = {3, 6};

                store32(counter.data, _local_address);

                return option_verdict::nak;
            }

            _peer_address = address;

            return option_verdict::accept;
        }
        case 129: // Primary-DNS-Server
            if (value.length != 6)
                return option_verdict::reject;

            _primary_dns = load32(value.data);

            return option_verdict::accept;
        case 131: // Secondary-DNS-Server
            if (value.length != 6)
                return option_verdict::reject;

            _secondary_dns = load32(value.data);

            return option_verdict::accept;
        default:
            return option_verdict::reject;
        }
    }

    void ipcp::revise(const control_option& value, bool rejected) {
        if (value.type != 3 || value.length != 6)
            return;

        if (rejected)
            _local_address = 0;
        else
            _local_address = load32(value.data);
    }

    void ipcp::reset() {
        _peer_address  = 0;
        _primary_dns   = 0;
        _secondary_dns = 0;
    }
} // namespace astia::ppp
