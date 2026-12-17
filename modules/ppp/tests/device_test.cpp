#include "../control.hpp"
#include "../device.hpp"
#include "../protocol.hpp"
#include "../serial.hpp"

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
    using astia::u64;
    using astia::u8;
    using astia::usz;

    using astia::ppp::code;
    using astia::ppp::decoder;
    using astia::ppp::device;
    using astia::ppp::protocol_ipcp;
    using astia::ppp::protocol_lcp;
    using astia::ppp::serial;

    struct captured {
        u16 protocol = 0;
        u8  data[1600]{};
        usz length = 0;
    };

    captured sent[64]{};
    u32      sent_count = 0;

    struct fake_port {
        astia::core::wait_queue queue{};
        u8                      input[512]{};
        usz                     input_length = 0;
        usz                     input_at     = 0;

        void push(span<const u8> data) {
            for (usz index = 0; index < data.size(); ++index) {
                input[input_length++] = data.data()[index];
            }

            queue.wake(1);
        }
    };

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

    astia::core::task<astia::i64> port_read(void* context, span<u8> buffer,
                                            astia::core::cltoken token) {
        auto& port = *static_cast<fake_port*>(context);

        while (port.input_at == port.input_length) {
            if (token.canceled())
                co_return -EAGAIN;

            const u64 generation = port.queue.generation();

            if (port.input_at != port.input_length)
                break;

            const auto waited = co_await port.queue.wait(1, generation, token);
            if (!waited)
                co_return -EAGAIN;
        }

        usz copied = 0;

        while (port.input_at < port.input_length && copied < buffer.size()) {
            buffer.data()[copied++] = port.input[port.input_at++];
        }

        co_return static_cast<astia::i64>(copied);
    }

    astia::error_t port_write(void* context, span<const u8> data) {
        auto& port = *static_cast<fake_port*>(context);

        (void) port;

        return transmit(nullptr, data);
    }

    struct peer_state {
        u32 lcp_phase  = 0;
        u32 ipcp_phase = 0;
    };

    void send_control(device& dev, u16 protocol, code value, u8 identifier,
                      span<const u8> options, fake_port* port = nullptr) {
        u8 packet[1600]{};

        const usz length = options.size() + 4;

        packet[0] = static_cast<u8>(value);
        packet[1] = identifier;
        packet[2] = static_cast<u8>(length >> 8);
        packet[3] = static_cast<u8>(length);

        for (usz index = 0; index < options.size(); ++index) {
            packet[4 + index] = options.data()[index];
        }

        if (port == nullptr) {
            dev.receive(protocol, span<const u8>(packet, length));

            return;
        }

        u8 wire[3200]{};

        const auto encoded =
            astia::ppp::encode(span<u8>(wire, sizeof wire), protocol,
                               span<const u8>(packet, length), 0xffffffff);

        assert(encoded.ok);

        port->push(span<const u8>(wire, encoded.length));
    }

    span<const u8> options_of(const captured& packet) {
        return span<const u8>(packet.data + 4, packet.length - 4);
    }

    void peer_lcp(device& dev, const captured& packet, peer_state& state,
                  fake_port* port = nullptr) {
        if (static_cast<code>(packet.data[0]) != code::configure_request)
            return;

        send_control(dev, protocol_lcp, code::configure_ack, packet.data[1],
                     options_of(packet), port);

        if (state.lcp_phase == 0) {
            state.lcp_phase = 1;

            const u8 options[] = {1, 4, 0x05, 0xdc, 2,    6,    0, 0, 0, 0,
                                  5, 6, 0xaa, 0xbb, 0xcc, 0xdd, 7, 2, 8, 2};

            send_control(dev, protocol_lcp, code::configure_request, 21,
                         span<const u8>(options, sizeof options), port);
        }
    }

    void peer_ipcp(device& dev, const captured& packet, peer_state& state,
                   fake_port* port = nullptr) {
        if (static_cast<code>(packet.data[0]) != code::configure_request)
            return;

        const span<const u8> options = options_of(packet);

        const bool asks_for_address = options.size() >= 6 && options.data()[0] == 3 &&
                                      options.data()[2] == 0 && options.data()[3] == 0 &&
                                      options.data()[4] == 0 && options.data()[5] == 0;

        if (state.ipcp_phase == 0 || asks_for_address) {
            state.ipcp_phase = 1;

            const u8 suggested[] = {3, 6, 10, 0, 0, 2};

            send_control(dev, protocol_ipcp, code::configure_nak, packet.data[1],
                         span<const u8>(suggested, sizeof suggested), port);

            return;
        }

        send_control(dev, protocol_ipcp, code::configure_ack, packet.data[1], options,
                     port);

        if (state.ipcp_phase == 1) {
            state.ipcp_phase = 2;

            const u8 peer[] = {3, 6, 10, 0, 0, 1};

            send_control(dev, protocol_ipcp, code::configure_request, 31,
                         span<const u8>(peer, sizeof peer), port);
        }
    }

    void test_bring_up() {
        sent_count = 0;

        astia::ppp::link link;

        link.set_transmit(&transmit, nullptr);

        device dev(link);

        auto task = dev.bring_up({});

        peer_state state{};

        u32 handled = 0;

        while (!task.done()) {
            task.resume();

            while (handled < sent_count) {
                const captured& packet = sent[handled++];

                if (packet.protocol == protocol_lcp)
                    peer_lcp(dev, packet, state);
                else if (packet.protocol == protocol_ipcp)
                    peer_ipcp(dev, packet, state);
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

    void test_run_over_a_serial_port() {
        sent_count = 0;

        astia::ppp::link link;

        link.set_transmit(&transmit, nullptr);

        device dev(link);

        fake_port port;
        serial    stream;

        stream.set_port(&port_read, &port_write, &port);

        auto task = dev.run(stream, {}, 0);

        peer_state state{};

        u32 handled = 0;
        u32 rounds  = 0;

        while (!task.done() && rounds < 128) {
            ++rounds;

            task.resume();

            while (handled < sent_count) {
                const captured& packet = sent[handled++];

                if (packet.protocol == protocol_lcp)
                    peer_lcp(dev, packet, state, &port);
                else if (packet.protocol == protocol_ipcp)
                    peer_ipcp(dev, packet, state, &port);
            }
        }

        assert(task.done());
        assert(!task.failed());
        assert(task.value() != nullptr);
        assert(*task.value());
        assert(dev.local_address() == 0x0a000002u);
        assert(dev.peer_address() == 0x0a000001u);
    }
} // namespace

int main() {
    test_bring_up();
    test_retries_give_up();
    test_run_over_a_serial_port();

    return 0;
}
