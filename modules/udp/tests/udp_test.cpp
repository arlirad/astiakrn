#include <astia/core/task.hpp>
#include <astia/net/checksum.hpp>
#include <astia/net/link.hpp>
#include <astia/net/protocol.hpp>

#include "../headers/udp.hpp"
#include "../proto/udp.hpp"
#include "../udp_socket.hpp"
#include "support/address_helper_host.hpp"
#include "support/timer_host.hpp"

#include <cassert>
#include <cstring>

namespace astia::core {
    /// The unit test drives tasks inline and never queues resumptions.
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

    constexpr u8 source_ip[4] = {10, 0, 0, 1};
    constexpr u8 local_ip[4]  = {10, 0, 0, 2};
    constexpr u8 peer_mac[6]  = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};

    /// Drive a task to completion in the test's single-threaded context.
    template <typename T>
    T drive(astia::core::task<T> task) {
        while (!task.done()) {
            task.resume();
        }

        assert(!task.failed());
        assert(task.value() != nullptr);

        return *task.value();
    }

    void put16(u8* data, u16 value) {
        data[0] = static_cast<u8>(value >> 8);
        data[1] = static_cast<u8>(value & 0xff);
    }

    u16 get16(const u8* data) {
        return static_cast<u16>((static_cast<u16>(data[0]) << 8) | data[1]);
    }

    astia::net::address address_of(const u8* bytes) {
        return astia::net::address::from_address(astia::net::address_family::inet, bytes,
                                                 4);
    }

    astia::udp::endpoint endpoint_of(const u8* address, u16 port) {
        astia::udp::endpoint value{};

        value.host = address_of(address);
        value.port = port;

        return value;
    }

    astia::udp::udp_pseudo_header pseudo_for(const u8* source, const u8* destination,
                                             u16 length) {
        astia::udp::udp_pseudo_header pseudo{};

        std::memcpy(pseudo.source, source, 4);
        std::memcpy(pseudo.destination, destination, 4);

        pseudo.length = length;

        return pseudo;
    }

    /// Build one datagram and return its wire length.  The checksum field is
    /// filled using the module helper; callers that need a bad checksum flip
    /// a byte afterwards.
    usz build_datagram(u8* packet, const u8* source, const u8* destination,
                       u16 source_port, u16 destination_port, const void* payload,
                       usz payload_length, bool with_checksum) {
        const u16 length = static_cast<u16>(astia::udp::header_bytes + payload_length);

        std::memset(packet, 0, length);
        put16(packet + 0, source_port);
        put16(packet + 2, destination_port);
        put16(packet + 4, length);
        put16(packet + 6, 0);

        if (payload_length != 0)
            std::memcpy(packet + astia::udp::header_bytes, payload, payload_length);

        if (with_checksum) {
            const u16 checksum = astia::udp::checksum(
                pseudo_for(source, destination, length), span<const u8>(packet, length));

            put16(packet + 6, checksum == 0 ? 0xffff : checksum);
        }

        return length;
    }

    struct capture_link final : astia::net::link {
        astia::net::address address = astia::net::address::from_packet(peer_mac, 6);

        astia::net::link_kind kind() const override {
            return astia::net::link_kind::ethernet;
        }

        astia::net::hardware_type hardware() const override {
            return astia::net::hardware_type::ethernet;
        }

        const astia::net::address& local_address() const override {
            return address;
        }

        astia::core::task<void> send(const astia::net::address&, astia::net::protocol_id,
                                     span<const u8>, astia::core::cltoken) override {
            co_return astia::error_t::enone;
        }

        void rx(astia::net::packet_view) override {}
    };

    struct capture_ipv4 final : astia::net::protocol {
        alignas(8) u8 datagram[2048]{};
        u32                     length  = 0;
        bool                    saw_udp = false;
        astia::net::protocol_id upper   = astia::net::protocol_id::none;
        astia::net::address     source{};
        astia::net::address     destination{};

        astia::net::protocol_id id() const override {
            return astia::net::protocol_id::ipv4;
        }

        void receive(const astia::net::protocol_packet&) override {}

        astia::core::task<void> send(const astia::net::protocol_tx& request) override {
            if (request.builder != nullptr) {
                const auto data = request.builder->data();

                length =
                    data.size() < sizeof datagram ? static_cast<u32>(data.size()) : 0;

                for (u32 index = 0; index < length; ++index) {
                    datagram[index] = data.data()[index];
                }
            }

            saw_udp     = request.upper == astia::net::protocol_id::udp;
            upper       = request.upper;
            source      = request.source;
            destination = request.destination;

            co_return astia::error_t::enone;
        }
    };

    void receive(astia::udp::udp_protocol& protocol, capture_link& link,
                 const u8* datagram, usz length, const u8* source = source_ip,
                 const u8* destination = local_ip) {
        astia::net::protocol_packet packet{};

        packet.egress         = &link;
        packet.source         = address_of(source);
        packet.destination    = address_of(destination);
        packet.payload.first  = span<const u8>(datagram, length);
        packet.payload.length = static_cast<u32>(length);

        protocol.receive(packet);
    }

    void test_checksum_vector() {
        alignas(8) u8 packet[64]{};

        const usz length =
            build_datagram(packet, source_ip, local_ip, 4000, 53, "hello", 5, true);

        assert(length == 13);
        assert(get16(packet + 6) == 0x982a);

        // A datagram carrying the computed checksum sums to zero.
        assert(astia::udp::checksum(pseudo_for(source_ip, local_ip, 13),
                                    span<const u8>(packet, length)) == 0);
    }

    void test_receive_demux(astia::udp::udp_protocol& protocol) {
        capture_link link;

        astia::udp::socket* socket = protocol.create();

        assert(socket != nullptr);
        assert(drive(socket->bind(endpoint_of(local_ip, 4000))) == 0);

        alignas(8) u8 packet[64]{};

        const usz length =
            build_datagram(packet, source_ip, local_ip, 1234, 4000, "hello", 5, true);

        receive(protocol, link, packet, length);

        assert(socket->readable());

        u8 payload[8]{};

        astia::udp::endpoint source{};

        const astia::udp::receive_result received =
            socket->try_receive(span<u8>(payload, sizeof payload), source);

        assert(received.length == 5);
        assert(received.datagram_length == 5);
        assert(std::memcmp(payload, "hello", 5) == 0);
        assert(source.host == address_of(source_ip));
        assert(source.port.value() == 1234);
        assert(received.destination == address_of(local_ip));
        assert(received.spec_dst == address_of(local_ip));
        // The capture link is not a registered device, so it has no wire index.
        assert(received.ifindex == 0);

        assert(socket->try_receive(span<u8>(payload, sizeof payload), source).length ==
               -EAGAIN);

        // A different destination port is not ours.
        const usz other =
            build_datagram(packet, source_ip, local_ip, 1234, 4001, "x", 1, true);

        receive(protocol, link, packet, other);
        assert(!socket->readable());

        // A zero checksum means "not computed" and must be accepted.
        const usz unchecked =
            build_datagram(packet, source_ip, local_ip, 1234, 4000, "no-sum", 6, false);

        receive(protocol, link, packet, unchecked);
        assert(socket->readable());
        assert(socket->try_receive(span<u8>(payload, sizeof payload), source).length ==
               6);

        // A receive task parks until RX queues the next datagram.
        u8 async_payload[8]{};

        astia::udp::endpoint async_source{};

        auto pending =
            socket->receive(span<u8>(async_payload, sizeof async_payload), async_source);

        assert(pending.resume());
        assert(!pending.done());

        const usz late =
            build_datagram(packet, source_ip, local_ip, 4321, 4000, "later", 5, true);

        receive(protocol, link, packet, late);

        while (!pending.done()) {
            pending.resume();
        }

        assert(!pending.failed());
        assert(pending.value() != nullptr);
        assert(pending.value()->length == 5);
        assert(pending.value()->datagram_length == 5);
        assert(std::memcmp(async_payload, "later", 5) == 0);
        assert(async_source.port.value() == 4321);

        protocol.destroy(socket);
    }

    void test_receive_truncation(astia::udp::udp_protocol& protocol) {
        capture_link link;

        astia::udp::socket* socket = protocol.create();

        assert(socket != nullptr);
        assert(drive(socket->bind(endpoint_of(local_ip, 4600))) == 0);

        alignas(8) u8 packet[256]{};

        u8 payload_bytes[100]{};

        for (usz index = 0; index < sizeof payload_bytes; ++index) {
            payload_bytes[index] = static_cast<u8>(index);
        }

        u8 payload[8]{};

        astia::udp::endpoint       source{};
        astia::udp::receive_result received{};

        // A short buffer keeps the leading bytes, reports only the copy, and
        // still exposes the real datagram size.
        usz length = build_datagram(packet, source_ip, local_ip, 1234, 4600,
                                    payload_bytes, sizeof payload_bytes, true);

        receive(protocol, link, packet, length);

        received = socket->try_receive(span<u8>(payload, sizeof payload), source);

        assert(received.length == 8);
        assert(received.datagram_length == 100);
        assert(std::memcmp(payload, payload_bytes, 8) == 0);

        // The truncated datagram was consumed exactly once and its storage
        // released.
        assert(!socket->readable());
        assert(socket->try_receive(span<u8>(payload, sizeof payload), source).length ==
               -EAGAIN);

        // An exact-fit buffer is not truncation.
        length = build_datagram(packet, source_ip, local_ip, 1234, 4600, payload_bytes,
                                sizeof payload, true);

        receive(protocol, link, packet, length);

        received = socket->try_receive(span<u8>(payload, sizeof payload), source);

        assert(received.length == 8);
        assert(received.datagram_length == 8);
        assert(std::memcmp(payload, payload_bytes, 8) == 0);

        // A zero-length datagram is still one queued datagram.
        length =
            build_datagram(packet, source_ip, local_ip, 1234, 4600, nullptr, 0, true);

        receive(protocol, link, packet, length);
        assert(socket->readable());

        received = socket->try_receive(span<u8>(payload, sizeof payload), source);

        assert(received.length == 0);
        assert(received.datagram_length == 0);
        assert(!socket->readable());

        // Two queued datagrams are delivered separately, never merged.
        length =
            build_datagram(packet, source_ip, local_ip, 1234, 4600, "hello", 5, true);

        receive(protocol, link, packet, length);

        length = build_datagram(packet, source_ip, local_ip, 1234, 4600, "abc", 3, true);

        receive(protocol, link, packet, length);

        std::memset(payload, 0, sizeof payload);

        received = socket->try_receive(span<u8>(payload, sizeof payload), source);

        assert(received.length == 5);
        assert(received.datagram_length == 5);
        assert(std::memcmp(payload, "hello", 5) == 0);

        std::memset(payload, 0xa5, sizeof payload);

        received = socket->try_receive(span<u8>(payload, sizeof payload), source);

        assert(received.length == 3);
        assert(received.datagram_length == 3);
        assert(std::memcmp(payload, "abc", 3) == 0);
        assert(!socket->readable());

        protocol.destroy(socket);
    }

    void test_receive_cancel(astia::udp::udp_protocol& protocol) {
        astia::udp::socket* socket = protocol.create();

        assert(socket != nullptr);
        assert(drive(socket->bind(endpoint_of(local_ip, 4500))) == 0);

        u8 payload[8]{};

        astia::udp::endpoint source{};

        auto pending = socket->receive(span<u8>(payload, sizeof payload), source);

        assert(pending.resume());
        assert(!pending.done());

        protocol.destroy(socket);

        assert(pending.done());
        assert(pending.value() != nullptr);
        assert(pending.value()->length == -ECANCELED);
    }

    void test_receive_timeout(astia::udp::udp_protocol& protocol) {
        astia::test::timer_reset();

        astia::udp::socket* socket = protocol.create();

        assert(socket != nullptr);
        assert(drive(socket->bind(endpoint_of(local_ip, 4600))) == 0);

        u8 payload[8]{};

        astia::udp::endpoint source{};

        auto pending =
            socket->receive(span<u8>(payload, sizeof payload), source, {}, 100);

        assert(pending.resume());
        assert(!pending.done());

        astia::test::timer_advance(100);

        while (!pending.done()) {
            assert(pending.resume());
        }

        assert(pending.value() != nullptr);
        assert(pending.value()->length == -EAGAIN);

        protocol.destroy(socket);
    }

    void test_receive_rejects(astia::udp::udp_protocol& protocol) {
        capture_link link;

        astia::udp::socket* socket = protocol.create();

        assert(socket != nullptr);
        assert(drive(socket->bind(endpoint_of(local_ip, 4100))) == 0);

        alignas(8) u8 packet[64]{};

        u8 payload[8]{};

        astia::udp::endpoint source{};

        usz length =
            build_datagram(packet, source_ip, local_ip, 1234, 4100, "hello", 5, true);

        // Corrupt payload after the checksum was computed.
        packet[astia::udp::header_bytes] ^= 0xff;

        receive(protocol, link, packet, length);
        assert(socket->try_receive(span<u8>(payload, sizeof payload), source).length ==
               -EAGAIN);

        // Length shorter than the header.
        length = build_datagram(packet, source_ip, local_ip, 1234, 4100, "", 0, true);

        put16(packet + 4, 4);
        receive(protocol, link, packet, length);
        assert(socket->try_receive(span<u8>(payload, sizeof payload), source).length ==
               -EAGAIN);

        // Length longer than the received payload.
        length =
            build_datagram(packet, source_ip, local_ip, 1234, 4100, "hello", 5, true);

        put16(packet + 4, static_cast<u16>(length + 8));
        receive(protocol, link, packet, length);
        assert(socket->try_receive(span<u8>(payload, sizeof payload), source).length ==
               -EAGAIN);

        // Destination port zero is invalid.
        length =
            build_datagram(packet, source_ip, local_ip, 1234, 4100, "hello", 5, true);

        put16(packet + 2, 0);
        receive(protocol, link, packet, length);
        assert(socket->try_receive(span<u8>(payload, sizeof payload), source).length ==
               -EAGAIN);

        // Wrong local address for an address-specific bind.
        length =
            build_datagram(packet, source_ip, source_ip, 1234, 4100, "hello", 5, true);

        receive(protocol, link, packet, length, source_ip, source_ip);
        assert(socket->try_receive(span<u8>(payload, sizeof payload), source).length ==
               -EAGAIN);

        // A connected socket only accepts its peer.
        assert(drive(socket->connect(endpoint_of(source_ip, 1234))) == 0);

        length =
            build_datagram(packet, source_ip, local_ip, 9999, 4100, "hello", 5, true);

        receive(protocol, link, packet, length);
        assert(socket->try_receive(span<u8>(payload, sizeof payload), source).length ==
               -EAGAIN);

        length =
            build_datagram(packet, source_ip, local_ip, 1234, 4100, "hello", 5, true);

        receive(protocol, link, packet, length);
        assert(socket->try_receive(span<u8>(payload, sizeof payload), source).length ==
               5);

        protocol.destroy(socket);
    }

    void test_bind_and_ports(astia::udp::udp_protocol& protocol) {
        astia::udp::socket* first  = protocol.create();
        astia::udp::socket* second = protocol.create();

        assert(first != nullptr && second != nullptr);

        assert(drive(first->bind(endpoint_of(local_ip, 4200))) == 0);
        assert(drive(second->bind(endpoint_of(local_ip, 4200))) == -EADDRINUSE);

        // Port 0 picks an ephemeral port, and binding twice fails.
        astia::udp::endpoint wildcard{};

        wildcard.port = 0;

        assert(drive(second->bind(wildcard)) == 0);
        assert(second->local().port.value() >= astia::udp::udp_protocol::ephemeral_first);
        assert(drive(second->bind(wildcard)) == -EINVAL);

        // Destroying the first socket releases its port.
        protocol.destroy(first);

        astia::udp::socket* third = protocol.create();

        assert(third != nullptr);
        assert(drive(third->bind(endpoint_of(local_ip, 4200))) == 0);

        // Malformed addresses are rejected.
        astia::udp::endpoint malformed{};

        malformed.host = astia::net::address::from_packet(peer_mac, 6);
        malformed.port = 4300;

        assert(drive(third->bind(malformed)) == -EINVAL);

        // Port sharing is opt-in on both sides.  4200 is owned without
        // reuse, so even a reuse request is refused.
        astia::udp::socket* shared = protocol.create();

        assert(shared != nullptr);
        shared->set_reuse(true);
        assert(drive(shared->bind(endpoint_of(local_ip, 4200))) == -EADDRINUSE);

        // Two reuse bindings share a port; it stays reserved until the last
        // one is destroyed.
        assert(drive(shared->bind(endpoint_of(local_ip, 4700))) == 0);

        astia::udp::socket* joined = protocol.create();

        assert(joined != nullptr);
        joined->set_reuse(true);
        assert(drive(joined->bind(endpoint_of(local_ip, 4700))) == 0);

        protocol.destroy(shared);

        astia::udp::socket* blocked = protocol.create();

        assert(blocked != nullptr);
        assert(drive(blocked->bind(endpoint_of(local_ip, 4700))) == -EADDRINUSE);

        protocol.destroy(blocked);
        protocol.destroy(joined);

        protocol.destroy(second);
        protocol.destroy(third);
    }

    void test_transmit(astia::udp::udp_protocol& protocol, capture_ipv4& ipv4) {
        capture_link link;

        astia::udp::socket* socket = protocol.create();

        assert(socket != nullptr);
        assert(drive(socket->bind(endpoint_of(local_ip, 4400))) == 0);

        u8 storage[64]{};

        astia::net::packet_builder builder(storage, sizeof storage);

        astia::udp::route path{};

        path.egress           = astia::net::link_ref::of(link);
        path.link_destination = astia::net::address::from_packet(peer_mac, 6);
        path.source           = address_of(local_ip);
        path.destination      = address_of(source_ip);

        const char payload[] = "ping";

        auto operation =
            socket->send(builder, span<const u8>(reinterpret_cast<const u8*>(payload), 4),
                         endpoint_of(source_ip, 53), path);

        while (!operation.done()) {
            operation.resume();
        }

        assert(!operation.failed());
        assert(operation.value() != nullptr);
        assert(*operation.value() == 4);

        assert(ipv4.saw_udp);
        assert(ipv4.upper == astia::net::protocol_id::udp);
        assert(ipv4.source == address_of(local_ip));
        assert(ipv4.destination == address_of(source_ip));
        assert(ipv4.length == astia::udp::header_bytes + 4);

        const auto* header =
            reinterpret_cast<const astia::udp::udp_header*>(ipv4.datagram);

        assert(header->source_port.value() == 4400);
        assert(header->destination_port.value() == 53);
        assert(header->length_value.value() == astia::udp::header_bytes + 4);
        assert(header->checksum_value.value() != 0);
        assert(std::memcmp(ipv4.datagram + astia::udp::header_bytes, "ping", 4) == 0);

        assert(astia::udp::checksum(pseudo_for(local_ip, source_ip, header->length_value),
                                    span<const u8>(ipv4.datagram, ipv4.length)) == 0);

        // An undersized builder fails cleanly instead of writing out of range.
        u8 small_storage[8]{};

        astia::net::packet_builder small(small_storage, sizeof small_storage);

        auto too_big =
            socket->send(small, span<const u8>(reinterpret_cast<const u8*>(payload), 4),
                         endpoint_of(source_ip, 53), path);

        while (!too_big.done()) {
            too_big.resume();
        }

        assert(!too_big.failed());
        assert(too_big.value() != nullptr);
        assert(*too_big.value() == -E2BIG);

        protocol.destroy(socket);
    }

    void test_transmit_stale_link(astia::udp::udp_protocol& protocol) {
        auto* transient = new capture_link;

        const astia::net::link_ref stale = astia::net::link_ref::of(*transient);

        assert(astia::net::resolve_link(stale).get() == transient);

        delete transient;

        assert(astia::net::resolve_link(stale).get() == nullptr);

        astia::udp::socket* socket = protocol.create();

        assert(socket != nullptr);
        assert(drive(socket->bind(endpoint_of(local_ip, 4700))) == 0);

        u8 storage[64]{};

        astia::net::packet_builder builder(storage, sizeof storage);

        astia::udp::route path{};

        path.egress           = stale;
        path.link_destination = astia::net::address::from_packet(peer_mac, 6);
        path.source           = address_of(local_ip);
        path.destination      = address_of(source_ip);

        const char payload[] = "ping";

        auto dead =
            socket->send(builder, span<const u8>(reinterpret_cast<const u8*>(payload), 4),
                         endpoint_of(source_ip, 53), path);

        while (!dead.done()) {
            dead.resume();
        }

        assert(!dead.failed());
        assert(dead.value() != nullptr);
        assert(*dead.value() == -ENODEV);

        capture_link live;

        path.egress = astia::net::link_ref::of(live);

        live.invalidate_identity();

        auto detached =
            socket->send(builder, span<const u8>(reinterpret_cast<const u8*>(payload), 4),
                         endpoint_of(source_ip, 53), path);

        while (!detached.done()) {
            detached.resume();
        }

        assert(!detached.failed());
        assert(detached.value() != nullptr);
        assert(*detached.value() == -ENODEV);

        protocol.destroy(socket);
    }
} // namespace

int main() {
    astia::udp::udp_protocol protocol;
    capture_ipv4             ipv4;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    test_checksum_vector();
    test_receive_demux(protocol);
    test_receive_truncation(protocol);
    test_receive_cancel(protocol);
    test_receive_timeout(protocol);
    test_receive_rejects(protocol);
    test_bind_and_ports(protocol);
    test_transmit(protocol, ipv4);
    test_transmit_stale_link(protocol);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);

    return 0;
}
