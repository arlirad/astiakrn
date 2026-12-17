#include "../link.hpp"

#include <cassert>
#include <coroutine>
#include <cstring>

namespace astia::core {
    bool schedule_resume(std::coroutine_handle<>, astia::u64) {
        return false;
    }

    void cancel_resume(std::coroutine_handle<>, astia::u64) {}
} // namespace astia::core

namespace {
    using astia::span;
    using astia::u16;
    using astia::u32;
    using astia::u8;
    using astia::usz;

    struct received_capture {
        u32                     calls   = 0;
        astia::net::protocol_id last_id = astia::net::protocol_id::none;
        u8                      data[2048]{};
        u32                     length = 0;
    };

    struct byte_capture {
        u8  data[4096]{};
        usz length = 0;
    };

    struct control_capture {
        u32 calls    = 0;
        u16 protocol = 0;
        u8  data[512]{};
        usz length = 0;
    };

    received_capture received;
    byte_capture     transmitted;
    control_capture  controlled;

    astia::error_t transmit(void*, span<const u8> data) {
        transmitted.length = data.size();

        for (usz index = 0; index < data.size(); ++index) {
            transmitted.data[index] = data.data()[index];
        }

        return astia::error_t::enone;
    }

    void control(void*, u16 protocol, span<const u8> information) {
        controlled.calls += 1;
        controlled.protocol = protocol;
        controlled.length   = information.size();

        for (usz index = 0; index < information.size(); ++index) {
            controlled.data[index] = information.data()[index];
        }
    }

    astia::net::packet_view view_of(const u8* data, u32 length) {
        astia::net::packet_view view{};

        view.first  = span<const u8>(data, length);
        view.length = length;

        return view;
    }

    void reset() {
        received    = {};
        transmitted = {};
        controlled  = {};
    }

    void test_send_frames_ipv4() {
        reset();

        astia::ppp::link link;

        link.set_transmit(&transmit, nullptr);

        const u8 payload[] = {0x45, 0x00, 0x00, 0x14, 0x01, 0x02};

        auto task = link.send(link.local_address(), astia::net::protocol_id::ipv4,
                              span<const u8>(payload, sizeof payload), {});

        while (!task.done()) {
            task.resume();
        }

        assert(!task.failed());
        assert(transmitted.length != 0);

        astia::ppp::decoder decode;

        bool got = false;

        for (usz index = 0; index < transmitted.length; ++index) {
            got = decode.feed(transmitted.data[index]) || got;
        }

        assert(got);
        assert(decode.protocol() == astia::ppp::protocol_ipv4);
        assert(decode.information().size() == sizeof payload);
        assert(std::memcmp(decode.information().data(), payload, sizeof payload) == 0);
    }

    void test_send_rejects_unknown_protocol() {
        reset();

        astia::ppp::link link;

        link.set_transmit(&transmit, nullptr);

        auto task = link.send(link.local_address(), astia::net::protocol_id::tcp,
                              span<const u8>(), {});

        while (!task.done()) {
            task.resume();
        }

        assert(task.failed());
        assert(task.error() == astia::error_t::enosys);
        assert(transmitted.length == 0);
    }

    void test_receive_dispatches_ipv4() {
        reset();

        astia::ppp::link link;

        link.set_transmit(&transmit, nullptr);

        const u8 payload[] = {0x45, 0x00, 0x00, 0x1c, 0x0a};
        u8       wire[64]{};

        const auto encoded =
            astia::ppp::encode(span<u8>(wire, sizeof wire), astia::ppp::protocol_ipv4,
                               span<const u8>(payload, sizeof payload));

        assert(encoded.ok);

        link.rx(view_of(wire, static_cast<u32>(encoded.length)));

        assert(received.calls == 1);
        assert(received.last_id == astia::net::protocol_id::ipv4);
        assert(received.length == sizeof payload);
        assert(std::memcmp(received.data, payload, sizeof payload) == 0);
    }

    void test_receive_routes_control_protocols() {
        reset();

        astia::ppp::link link;

        link.set_transmit(&transmit, nullptr);
        link.set_control(&control, nullptr);

        const u8 lcp[] = {0x01, 0x01, 0x00, 0x04};
        u8       wire[64]{};

        const auto encoded =
            astia::ppp::encode(span<u8>(wire, sizeof wire), astia::ppp::protocol_lcp,
                               span<const u8>(lcp, sizeof lcp));

        assert(encoded.ok);

        link.rx(view_of(wire, static_cast<u32>(encoded.length)));

        assert(controlled.calls == 1);
        assert(controlled.protocol == astia::ppp::protocol_lcp);
        assert(controlled.length == sizeof lcp);
        assert(std::memcmp(controlled.data, lcp, sizeof lcp) == 0);
        assert(received.calls == 0);
    }

    void test_receive_drops_corrupt_frames() {
        reset();

        astia::ppp::link link;

        link.set_transmit(&transmit, nullptr);

        const u8 payload[] = {0x45, 0x00};
        u8       wire[64]{};

        auto encoded =
            astia::ppp::encode(span<u8>(wire, sizeof wire), astia::ppp::protocol_ipv4,
                               span<const u8>(payload, sizeof payload));

        assert(encoded.ok);

        wire[encoded.length - 2] ^= 0x55;

        link.rx(view_of(wire, static_cast<u32>(encoded.length)));

        assert(received.calls == 0);
    }
} // namespace

namespace astia::net {
    void rx(protocol_id, const protocol_packet&) {}

    void rx(protocol_id id, link&, const address&, packet_view payload) {
        received.calls += 1;
        received.last_id = id;
        received.length  = payload.length;

        if (payload.length != 0)
            (void) payload.copy_to(received.data, payload.length);
    }
} // namespace astia::net

int main() {
    test_send_frames_ipv4();
    test_send_rejects_unknown_protocol();
    test_receive_dispatches_ipv4();
    test_receive_routes_control_protocols();
    test_receive_drops_corrupt_frames();

    return 0;
}
