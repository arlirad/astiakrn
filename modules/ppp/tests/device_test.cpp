#include "../control.hpp"
#include "../device.hpp"
#include "../protocol.hpp"

#include <cassert>
#include <coroutine>
#include <cstring>

namespace astia::core {
    bool schedule_resume(std::coroutine_handle<>, astia::u64) {
        return false;
    }

    void cancel_resume(std::coroutine_handle<>, astia::u64) {}
} // namespace astia::core

namespace astia::net {
    void rx(protocol_id, const protocol_packet&) {}

    void rx(protocol_id, link&, const address&, packet_view) {}
} // namespace astia::net

namespace {
    using astia::span;
    using astia::u16;
    using astia::u32;
    using astia::u8;
    using astia::usz;

    using astia::ppp::code;
    using astia::ppp::decoder;
    using astia::ppp::device;
    using astia::ppp::protocol_ipcp;
    using astia::ppp::protocol_lcp;

    struct captured {
        u16 protocol = 0;
        u8  data[1600]{};
        usz length = 0;
    };

    captured sent[64]{};
    u32      sent_count = 0;

    astia::error_t transmit(void*, span<const u8> data) {
        decoder decode;

        // Our LCP asks the peer for ACCM 0, so its receiver maps nothing.
        decode.set_receive_accm(0);

        bool complete = false;

        for (usz index = 0; index < data.size(); ++index) {
            complete = decode.feed(data[index]) || complete;
        }

        assert(complete);
        assert(sent_count < 64);

        sent[sent_count].protocol = decode.protocol();
        sent[sent_count].length   = decode.information().size();

        for (usz index = 0; index < decode.information().size(); ++index) {
            sent[sent_count].data[index] = decode.information().data()[index];
        }

        ++sent_count;

        return astia::error_t::enone;
    }

    void send_control(device& dev, u16 protocol, code value, u8 identifier,
                      span<const u8> options) {
        u8 packet[1600]{};

        const usz length = options.size() + 4;

        packet[0] = static_cast<u8>(value);
        packet[1] = identifier;
        packet[2] = static_cast<u8>(length >> 8);
        packet[3] = static_cast<u8>(length);

        for (usz index = 0; index < options.size(); ++index) {
            packet[4 + index] = options.data()[index];
        }

        dev.receive(protocol, span<const u8>(packet, length));
    }

    span<const u8> options_of(const captured& packet) {
        return span<const u8>(packet.data + 4, packet.length - 4);
    }

    void peer_lcp(device& dev, const captured& packet) {
        static u32 phase = 0;

        if (static_cast<code>(packet.data[0]) != code::configure_request)
            return;

        send_control(dev, protocol_lcp, code::configure_ack, packet.data[1],
                     options_of(packet));

        if (phase == 0) {
            phase = 1;

            const u8 options[] = {1, 4, 0x05, 0xdc, 2,    6,    0, 0, 0, 0,
                                  5, 6, 0xaa, 0xbb, 0xcc, 0xdd, 7, 2, 8, 2};

            send_control(dev, protocol_lcp, code::configure_request, 21,
                         span<const u8>(options, sizeof options));
        }
    }

    void peer_ipcp(device& dev, const captured& packet) {
        static u32 phase = 0;

        if (static_cast<code>(packet.data[0]) != code::configure_request)
            return;

        const span<const u8> options = options_of(packet);

        const bool asks_for_address = options.size() >= 6 && options.data()[0] == 3 &&
                                      options.data()[2] == 0 && options.data()[3] == 0 &&
                                      options.data()[4] == 0 && options.data()[5] == 0;

        if (phase == 0 || asks_for_address) {
            phase = 1;

            const u8 suggested[] = {3, 6, 10, 0, 0, 2};

            send_control(dev, protocol_ipcp, code::configure_nak, packet.data[1],
                         span<const u8>(suggested, sizeof suggested));

            return;
        }

        send_control(dev, protocol_ipcp, code::configure_ack, packet.data[1], options);

        if (phase == 1) {
            phase = 2;

            const u8 peer[] = {3, 6, 10, 0, 0, 1};

            send_control(dev, protocol_ipcp, code::configure_request, 31,
                         span<const u8>(peer, sizeof peer));
        }
    }

    void test_bring_up() {
        sent_count = 0;

        astia::ppp::link link;

        link.set_transmit(&transmit, nullptr);

        device dev(link);

        auto task = dev.bring_up({});

        u32 handled = 0;

        while (!task.done()) {
            task.resume();

            while (handled < sent_count) {
                const captured& packet = sent[handled++];

                if (packet.protocol == protocol_lcp)
                    peer_lcp(dev, packet);
                else if (packet.protocol == protocol_ipcp)
                    peer_ipcp(dev, packet);
            }
        }

        assert(!task.failed());
        assert(task.value() != nullptr);
        assert(*task.value());
        assert(dev.local_address() == 0x0a000002u);
        assert(dev.peer_address() == 0x0a000001u);
    }

    void test_retries_give_up() {
        sent_count = 0;

        astia::ppp::link link;

        link.set_transmit(&transmit, nullptr);

        device dev(link);

        auto task = dev.bring_up({});

        task.resume();

        for (u32 tick = 0; tick < astia::ppp::negotiator::max_configure + 2; ++tick) {
            dev.tick();
            task.resume();
        }

        assert(task.done());
        assert(task.value() != nullptr);
        assert(!*task.value());
    }
} // namespace

int main() {
    test_bring_up();
    test_retries_give_up();

    return 0;
}
