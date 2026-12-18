#include "../control.hpp"

#include <cassert>
#include <cstring>

namespace {
    using astia::span;
    using astia::u16;
    using astia::u32;
    using astia::u8;
    using astia::usz;

    using astia::ppp::code;
    using astia::ppp::control_option;
    using astia::ppp::ipcp;
    using astia::ppp::lcp;
    using astia::ppp::negotiator;
    using astia::ppp::option_verdict;

    struct captured {
        u16 protocol = 0;
        u8  data[1600]{};
        usz length = 0;
    };

    struct owner final : astia::ppp::control_owner {
        captured sent[32]{};
        u32      count  = 0;
        u32      opened = 0;
        u32      closed = 0;

        void control_transmit(u16 protocol, span<const u8> packet) override {
            assert(count < 32);

            sent[count].protocol = protocol;
            sent[count].length   = packet.size();

            for (usz index = 0; index < packet.size(); ++index) {
                sent[count].data[index] = packet.data()[index];
            }

            ++count;
        }

        void control_opened(u16) override {
            ++opened;
        }

        void control_closed(u16) override {
            ++closed;
        }

        const captured& last() const {
            assert(count != 0);

            return sent[count - 1];
        }

        code last_code() const {
            return static_cast<code>(last().data[0]);
        }
    };

    usz build(u8* out, usz capacity, code value, u8 identifier, span<const u8> data) {
        const usz length = data.size() + 4;

        assert(length <= capacity);

        out[0] = static_cast<u8>(value);
        out[1] = identifier;
        out[2] = static_cast<u8>(length >> 8);
        out[3] = static_cast<u8>(length);

        for (usz index = 0; index < data.size(); ++index) {
            out[4 + index] = data.data()[index];
        }

        return length;
    }

    /// The data field of a captured control packet.
    span<const u8> payload(const captured& packet) {
        return span<const u8>(packet.data + 4, packet.length - 4);
    }

    bool has_option(span<const u8> options, u8 type) {
        usz at = 0;

        while (at + 2 <= options.size()) {
            const u8 length = options.data()[at + 1];

            if (length < 2 || at + length > options.size())
                return false;

            if (options.data()[at] == type)
                return true;

            at += length;
        }

        return false;
    }

    const u8* find_option(span<const u8> options, u8 type) {
        usz at = 0;

        while (at + 2 <= options.size()) {
            const u8 length = options.data()[at + 1];

            if (length < 2 || at + length > options.size())
                return nullptr;

            if (options.data()[at] == type)
                return options.data() + at;

            at += length;
        }

        return nullptr;
    }

    void test_lcp_bring_up() {
        owner o;
        lcp   value(o);

        value.set_magic(0x11223344);
        value.configure({1500, 0, true, true});
        value.start();

        assert(o.count == 1);
        assert(o.last().protocol == astia::ppp::protocol_lcp);
        assert(o.last_code() == code::configure_request);

        u8 packet[128]{};

        // Accept our request exactly.
        const span<const u8> request = payload(o.last());

        usz length =
            build(packet, sizeof packet, code::configure_ack, o.last().data[1], request);

        value.receive(span<const u8>(packet, length));

        assert(value.current() == negotiator::state::ack_rcvd);

        // The peer opens with its own options (MRU, ACCM, magic, PFC, ACFC).
        const u8 peer_options[] = {1, 4, 0x05, 0xdc, 2,    6,    0x00, 0x00, 0x00, 0x00,
                                   5, 6, 0xaa, 0xbb, 0xcc, 0xdd, 7,    2,    8,    2};

        length = build(packet, sizeof packet, code::configure_request, 9,
                       span<const u8>(peer_options, sizeof peer_options));

        value.receive(span<const u8>(packet, length));

        assert(value.current() == negotiator::state::opened);
        assert(o.opened == 1);
        assert(o.last_code() == code::configure_ack);
        assert(value.peer_mru() == 1500);
        assert(value.peer_accm() == 0);
        assert(value.peer_protocol_compression());
        assert(value.peer_address_compression());
    }

    void test_lcp_nak_revises_mru() {
        owner o;
        lcp   value(o);

        value.configure({1500, 0, true, true});
        value.start();

        u8 packet[64]{};

        const u8  nak[]  = {1, 4, 0x02, 0x40}; // MRU 576
        const usz length = build(packet, sizeof packet, code::configure_nak,
                                 o.last().data[1], span<const u8>(nak, sizeof nak));

        value.receive(span<const u8>(packet, length));

        assert(value.current() == negotiator::state::req_sent);
        assert(o.count == 2);
        assert(o.last_code() == code::configure_request);

        const u8* mru = find_option(payload(o.last()), 1);

        assert(mru != nullptr);
        assert(mru[2] == 0x02 && mru[3] == 0x40);
    }

    void test_lcp_reject_drops_option() {
        owner o;
        lcp   value(o);

        value.configure({1500, 0, true, true});
        value.start();

        u8 packet[64]{};

        const u8  rejected[] = {7, 2}; // PFC
        const usz length =
            build(packet, sizeof packet, code::configure_reject, o.last().data[1],
                  span<const u8>(rejected, sizeof rejected));

        value.receive(span<const u8>(packet, length));

        assert(o.count == 2);
        assert(!has_option(payload(o.last()), 7));
        assert(has_option(payload(o.last()), 8));
    }

    void test_lcp_magic_loopback_is_nak() {
        owner o;
        lcp   value(o);

        value.set_magic(0x12345678);
        value.start();

        u8 packet[64]{};

        const u8  options[] = {5, 6, 0x12, 0x34, 0x56, 0x78};
        const usz length    = build(packet, sizeof packet, code::configure_request, 3,
                                    span<const u8>(options, sizeof options));

        value.receive(span<const u8>(packet, length));

        assert(o.last_code() == code::configure_nak);
    }

    void test_lcp_terminate() {
        owner o;
        lcp   value(o);

        value.start();

        u8 packet[16]{};

        const usz length =
            build(packet, sizeof packet, code::terminate_request, 4, span<const u8>());

        value.receive(span<const u8>(packet, length));

        assert(value.current() == negotiator::state::closed);
        assert(o.last_code() == code::terminate_ack);
        assert(o.last().data[1] == 4);
    }

    void test_lcp_retransmission_gives_up() {
        owner o;
        lcp   value(o);

        value.start();

        for (u32 attempt = 0; attempt <= negotiator::max_configure; ++attempt) {
            (void) value.tick();
        }

        assert(value.current() == negotiator::state::closed);
    }

    void test_ipcp_address_negotiation() {
        owner o;
        ipcp  value(o);

        value.set_local_address(0);
        value.start();

        u8 packet[64]{};

        // The peer suggests an address.
        const u8 nak[] = {3, 6, 10, 0, 0, 2};
        usz length = build(packet, sizeof packet, code::configure_nak, o.last().data[1],
                           span<const u8>(nak, sizeof nak));

        value.receive(span<const u8>(packet, length));

        assert(value.local_address() == 0x0a000002u);

        const u8* address = find_option(payload(o.last()), 3);

        assert(address != nullptr);
        assert(address[2] == 10 && address[5] == 2);

        // The peer accepts it.
        length = build(packet, sizeof packet, code::configure_ack, o.last().data[1],
                       payload(o.last()));

        value.receive(span<const u8>(packet, length));

        assert(value.current() == negotiator::state::ack_rcvd);

        // The peer's own request names its address.
        const u8 peer[] = {3, 6, 10, 0, 0, 1};

        length = build(packet, sizeof packet, code::configure_request, 8,
                       span<const u8>(peer, sizeof peer));

        value.receive(span<const u8>(packet, length));

        assert(value.current() == negotiator::state::opened);
        assert(value.peer_address() == 0x0a000001u);
        assert(o.opened == 1);
    }

    void test_ipcp_naks_zero_peer_address() {
        owner o;
        ipcp  value(o);

        value.set_local_address(0x0a000002u);
        value.start();

        u8 packet[64]{};

        const u8  peer[] = {3, 6, 0, 0, 0, 0};
        const usz length = build(packet, sizeof packet, code::configure_request, 5,
                                 span<const u8>(peer, sizeof peer));

        value.receive(span<const u8>(packet, length));

        assert(o.last_code() == code::configure_nak);
    }
} // namespace

int main() {
    test_lcp_bring_up();
    test_lcp_nak_revises_mru();
    test_lcp_reject_drops_option();
    test_lcp_magic_loopback_is_nak();
    test_lcp_terminate();
    test_lcp_retransmission_gives_up();
    test_ipcp_address_negotiation();
    test_ipcp_naks_zero_peer_address();

    return 0;
}
