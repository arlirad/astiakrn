#include <astia/arch/cpu.hpp>
#include <astia/core/task.hpp>
#include <astia/fs/ready.hpp>
#include <astia/net/checksum.hpp>
#include <astia/net/link.hpp>
#include <astia/net/multicast.hpp>
#include <astia/net/neighbour.hpp>
#include <astia/net/protocol.hpp>
#include <astia/net/registry.hpp>
#include <astia/net/route.hpp>

#include "../../tcp/proto/tcp.hpp"
#include "../discoverers/arp.hpp"
#include "../headers/icmp.hpp"
#include "../headers/ipv4.hpp"
#include "../loopback.hpp"
#include "../proto/icmp.hpp"
#include "../proto/igmp.hpp"
#include "../proto/ipv4.hpp"
#include "../raw/raw_socket.hpp"
#include "../raw/raw_table.hpp"
#include "../types/address_helper.hpp"
#include "support/timer_host.hpp"

#include <cassert>

namespace astia::core {
    /// The unit test drives tasks inline and never queues resumptions.
    bool schedule_resume(std::coroutine_handle<>, astia::u64) {
        return false;
    }

    void cancel_resume(std::coroutine_handle<>, astia::u64) {}
} // namespace astia::core

namespace astia::arch {
    u64 cycle_counter() {
        static u64 value = 0;

        return (++value) * 0x9e3779b97f4a7c15ull;
    }
} // namespace astia::arch

namespace astia::crypto {
    // No CSPRNG in the host build: TCP falls back to clock-derived ISNs.
    bool random_bytes(void*, astia::usz) {
        return false;
    }
} // namespace astia::crypto

namespace astia::fs {
    int   notify_ready_calls  = 0;
    file* notify_ready_target = nullptr;

    void notify_ready(file* value) {
        ++notify_ready_calls;

        notify_ready_target = value;
    }
} // namespace astia::fs

namespace astia::mm::heap {
    optional<u8*> alloc(usz) {
        return error_t::enomem;
    }

    void free(void*) {}
} // namespace astia::mm::heap

namespace {
    using astia::span;
    using astia::u16;
    using astia::u32;
    using astia::u8;
    using astia::usz;
    using astia::net::internet_checksum_value;

    constexpr usz payload_size  = 32;
    constexpr usz datagram_size = 20 + 8 + payload_size;

    constexpr u8         source_mac[6]      = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
    constexpr u8         local_mac[6]       = {0x52, 0x54, 0x00, 0xaa, 0xbb, 0xcc};
    constexpr u8         peer_mac[6]        = {0x52, 0x55, 0x0a, 0x00, 0x02, 0x02};
    constexpr u8         peer_ip[4]         = {10, 0, 2, 2};
    constexpr astia::u32 test_local_address = 0x0A00020Fu; // 10.0.2.15
    constexpr u8         our_ip[4]          = {static_cast<u8>(test_local_address >> 24),
                                               static_cast<u8>(test_local_address >> 16),
                                               static_cast<u8>(test_local_address >> 8),
                                               static_cast<u8>(test_local_address)};

    void put16(u8* data, u16 value) {
        data[0] = static_cast<u8>(value >> 8);
        data[1] = static_cast<u8>(value & 0xff);
    }

    u16 get16(const u8* data) {
        return static_cast<u16>((static_cast<u16>(data[0]) << 8) | data[1]);
    }

    void refresh_icmp_checksum(u8* packet) {
        put16(packet + 22, 0);
        put16(packet + 22, internet_checksum_value(packet + 20, datagram_size - 20));
    }

    void refresh_ip_checksum(u8* packet) {
        put16(packet + 10, 0);
        put16(packet + 10, internet_checksum_value(packet, 20));
    }

    void fill_ipv4_header(u8* packet, u16 total_length, u8 protocol) {
        for (usz index = 0; index < 20; ++index) {
            packet[index] = 0;
        }

        packet[0] = 0x45; // version 4, IHL 5

        put16(packet + 2, total_length);
        put16(packet + 4, 0x1234);
        put16(packet + 6, 0x4000); // don't fragment

        packet[8]  = 64;
        packet[9]  = protocol;
        packet[12] = 192;
        packet[13] = 168;
        packet[14] = 1;
        packet[15] = 10; // source
        packet[16] = our_ip[0];
        packet[17] = our_ip[1];
        packet[18] = our_ip[2];
        packet[19] = our_ip[3]; // destination

        refresh_ip_checksum(packet);
    }

    void make_echo_request(u8* packet) {
        fill_ipv4_header(packet, datagram_size, 1); // ICMP

        packet[20] = 8; // echo request
        packet[21] = 0;

        put16(packet + 24, 0x55aa);
        put16(packet + 26, 7);

        for (usz index = 0; index < payload_size; ++index) {
            packet[28 + index] = static_cast<u8>(index + 1);
        }

        refresh_icmp_checksum(packet);
    }

    astia::net::packet_view payload_view(const u8* data, usz length) {
        astia::net::packet_view packet{};

        packet.first  = span<const u8>(data, length);
        packet.length = static_cast<u32>(length);

        return packet;
    }

    astia::ip::ipv4_protocol  ipv4_handler{};
    astia::ip::arp_protocol   arp_handler{};
    astia::ip::arp_discoverer arp_discoverer{};
    astia::ip::igmp_protocol  igmp_handler{};

    void igmp_changed(const astia::net::multicast_change& value) {
        igmp_handler.membership_changed(value);
    }

    usz make_arp(u8* packet, u16 operation, const u8* sender_hardware,
                 const u8* sender_protocol, const u8* target_hardware,
                 const u8* target_protocol) {
        constexpr usz hardware_length = 6;
        constexpr usz protocol_length = 4;

        put16(packet, 1); // Ethernet
        put16(packet + 2, 0x0800);

        packet[4] = hardware_length;
        packet[5] = protocol_length;

        put16(packet + 6, operation);

        u8* sha = packet + 8;
        u8* spa = sha + hardware_length;
        u8* tha = spa + protocol_length;
        u8* tpa = tha + hardware_length;

        for (usz index = 0; index < hardware_length; ++index) {
            sha[index] = sender_hardware[index];
            tha[index] = target_hardware[index];
        }

        for (usz index = 0; index < protocol_length; ++index) {
            spa[index] = sender_protocol[index];
            tpa[index] = target_protocol[index];
        }

        return 8 + 2 * hardware_length + 2 * protocol_length;
    }

    struct capture_link final : astia::net::link {
        static constexpr u32 capture_size = 2048;
        static constexpr u32 max_frames   = 16;

        u8                      capture[capture_size]{};
        u32                     captured  = 0;
        u32                     sends     = 0;
        u16                     mtu_value = astia::net::default_mtu;
        astia::net::protocol_id protocol  = astia::net::protocol_id::none;
        astia::net::address     destination{};
        astia::net::address     address{};

        u8  frames[max_frames][capture_size]{};
        u32 frame_lengths[max_frames]{};
        u32 frame_count = 0;

        astia::net::link_kind kind() const override {
            return astia::net::link_kind::ethernet;
        }

        astia::net::hardware_type hardware() const override {
            return astia::net::hardware_type::ethernet;
        }

        astia::net::mtu maximum_transfer_unit() const override {
            return astia::net::mtu{mtu_value};
        }

        // The IPv4 group mapping an Ethernet link provides; the eth unit
        // test covers the real implementation.
        astia::net::address multicast_address(u32 group) const override {
            const u8 bytes[6] = {0x01,
                                 0x00,
                                 0x5e,
                                 static_cast<u8>((group >> 16) & 0x7f),
                                 static_cast<u8>((group >> 8) & 0xff),
                                 static_cast<u8>(group)};

            return astia::net::address::from_packet(bytes, 6);
        }

        const astia::net::address& local_address() const override {
            return address;
        }

        astia::core::task<void> send(const astia::net::address& dst,
                                     astia::net::protocol_id id, span<const u8> payload,
                                     astia::core::cltoken token) override {
            (void) token;
            destination = dst;
            protocol    = id;
            captured    = 0;
            ++sends;

            for (usz index = 0; index < payload.size(); ++index)
                capture[index] = payload[index];

            captured = static_cast<u32>(payload.size());

            if (frame_count < max_frames) {
                for (usz index = 0; index < payload.size(); ++index) {
                    frames[frame_count][index] = payload[index];
                }

                frame_lengths[frame_count] = static_cast<u32>(payload.size());
            }

            ++frame_count;

            co_return astia::error_t::enone;
        }

        void rx(astia::net::packet_view) override {}
    };

    void dispatch_ipv4(capture_link& link, span<const u8> backing, u32 declared) {
        const astia::ip::ipv4_address local{test_local_address};

        link.address = astia::net::address::from_packet(local_mac, 6);

        (void) link.assign_address(
            astia::net::protocol_id::ipv4,
            span<const u8>(local.bytes(), astia::ip::ipv4_address::size));

        astia::net::protocol_packet packet{};

        packet.egress         = &link;
        packet.link_source    = astia::net::address::from_packet(source_mac, 6);
        packet.payload.first  = backing;
        packet.payload.length = declared;

        ipv4_handler.receive(packet);
    }

    void receive(capture_link& link, const u8* datagram, usz length) {
        dispatch_ipv4(link, span<const u8>(datagram, length), static_cast<u32>(length));
    }

    void test_build_echo_reply() {
        u8 request[datagram_size]{};
        u8 message[datagram_size - 20]{};

        make_echo_request(request);

        const usz length =
            astia::ip::build_echo_reply(payload_view(request + 20, datagram_size - 20),
                                        span<u8>(message, sizeof message));

        assert(length == datagram_size - 20);
        assert(message[0] == 0); // echo reply
        assert(message[1] == 0);
        assert(internet_checksum_value(message, length) == 0);

        assert(get16(message + 4) == 0x55aa);
        assert(get16(message + 6) == 7);

        for (usz index = 0; index < payload_size; ++index) {
            assert(message[8 + index] == request[28 + index]);
        }
    }

    void test_builder_rejects_invalid() {
        u8 request[datagram_size]{};
        u8 message[datagram_size - 20]{};

        const auto build = [&]() {
            return astia::ip::build_echo_reply(
                payload_view(request + 20, datagram_size - 20),
                span<u8>(message, sizeof message));
        };

        make_echo_request(request);

        request[20] = 0; // echo reply

        refresh_icmp_checksum(request);
        assert(build() == 0);

        make_echo_request(request);

        request[28] ^= 0xff; // corrupt the ICMP checksum

        assert(build() == 0);

        make_echo_request(request);
        assert(astia::ip::build_echo_reply(payload_view(request + 20, datagram_size - 20),
                                           span<u8>(message, 8)) == 0);
    }

    void test_receive_echo_request() {
        u8 request[datagram_size]{};

        capture_link link;

        make_echo_request(request);

        receive(link, request, sizeof request);

        assert(link.captured == datagram_size);
        assert(link.protocol == astia::net::protocol_id::ipv4);
        assert(link.destination.family == astia::net::address_family::packet);
        assert(link.destination.length == 6);

        for (u32 index = 0; index < 6; ++index) {
            assert(link.destination.bytes[index] == source_mac[index]);
        }

        // The IPv4 layer built the header: addresses are swapped.
        assert(link.capture[12] == our_ip[0] && link.capture[13] == our_ip[1] &&
               link.capture[14] == our_ip[2] && link.capture[15] == our_ip[3]);
        assert(link.capture[16] == 192 && link.capture[17] == 168 &&
               link.capture[18] == 1 && link.capture[19] == 10);
        assert(get16(link.capture + 2) == datagram_size);
        assert(link.capture[8] == 64);
        assert(internet_checksum_value(link.capture, 20) == 0);

        assert(link.capture[20] == 0); // echo reply
        assert(internet_checksum_value(link.capture + 20, datagram_size - 20) == 0);
    }

    void test_receive_rejects_truncated_padded_frame() {
        constexpr usz padding = 16;
        u8            frame[datagram_size + padding]{};

        capture_link link;

        make_echo_request(frame);

        for (usz index = datagram_size; index < sizeof frame; ++index) {
            frame[index] = 0xa5;
        }

        // The backing span holds a full, valid echo request, but the declared
        // packet length ends inside the ICMP body.  The parser must reject the
        // truncated datagram rather than treat the padding as packet data.
        dispatch_ipv4(link, span<const u8>(frame, sizeof frame),
                      static_cast<u32>(datagram_size - 4));

        assert(link.captured == 0);
    }

    void test_build_echo_reply_ignores_padding() {
        constexpr usz padding = 16;
        u8            frame[datagram_size + padding]{};
        u8            message[datagram_size - 20]{};

        make_echo_request(frame);

        for (usz index = datagram_size; index < sizeof frame; ++index) {
            frame[index] = 0xa5;
        }

        astia::net::packet_view request{};

        request.first  = span<const u8>(frame + 20, sizeof frame - 20);
        request.length = datagram_size - 20;

        const usz length =
            astia::ip::build_echo_reply(request, span<u8>(message, sizeof message));

        assert(length == datagram_size - 20);

        for (usz index = 0; index < payload_size; ++index) {
            assert(message[8 + index] == frame[28 + index]);
        }
    }

    void test_receive_ignores_foreign_destination() {
        u8 request[datagram_size]{};

        capture_link link;

        make_echo_request(request);

        request[16] = 10;
        request[17] = 0;
        request[18] = 2;
        request[19] = 16;

        refresh_ip_checksum(request);

        receive(link, request, sizeof request);

        assert(link.captured == 0);
    }

    void test_unclaimed_protocol_reports_unreachable() {
        u8 request[datagram_size]{};

        capture_link link;

        make_echo_request(request);

        request[9] = 132; // SCTP, not registered in this test

        refresh_ip_checksum(request);

        receive(link, request, sizeof request);

        // The host answers with ICMP protocol unreachable, quoting the
        // original header.
        assert(link.protocol == astia::net::protocol_id::ipv4);
        assert(link.captured == 20 + 8 + 20 + 8);
        assert(internet_checksum_value(link.capture, 20) == 0);
        assert(link.capture[20] == 3); // destination unreachable
        assert(link.capture[21] == 2); // protocol unreachable
        assert(internet_checksum_value(link.capture + 20, 8 + 20 + 8) == 0);
        assert(get16(link.capture + 26) == 0); // unused

        // Source and destination are swapped.
        assert(link.capture[12] == our_ip[0] && link.capture[15] == our_ip[3]);
        assert(link.capture[16] == 192 && link.capture[19] == 10);

        // The quoted header is the original datagram's.
        assert(link.capture[28] == 0x45);
        assert(link.capture[37] == 132);
    }

    void test_zero_ttl_reports_time_exceeded() {
        u8 request[datagram_size]{};

        capture_link link;

        make_echo_request(request);

        request[8] = 0; // TTL exhausted

        refresh_ip_checksum(request);

        receive(link, request, sizeof request);

        assert(link.protocol == astia::net::protocol_id::ipv4);
        assert(link.capture[20] == 11); // time exceeded
        assert(link.capture[21] == 0);
        assert(internet_checksum_value(link.capture + 20, link.captured - 20) == 0);
    }

    void test_no_error_for_an_icmp_error() {
        u8 request[datagram_size]{};

        capture_link link;

        make_echo_request(request);

        request[8]  = 0; // TTL exhausted
        request[20] = 3; // the payload is already an ICMP error
        request[21] = 1;

        refresh_ip_checksum(request);
        refresh_icmp_checksum(request);

        receive(link, request, sizeof request);

        assert(link.sends == 0);
    }

    void test_no_error_for_multicast() {
        u8 request[datagram_size]{};

        capture_link link;

        make_echo_request(request);

        request[8]  = 0; // TTL exhausted
        request[16] = 224;
        request[17] = 0;
        request[18] = 0;
        request[19] = 1; // all-hosts

        refresh_ip_checksum(request);

        receive(link, request, sizeof request);

        // Never answer a multicast destination.
        assert(link.sends == 0);
    }

    void test_receive_rejects_bad_ip_checksum() {
        u8 request[datagram_size]{};

        capture_link link;

        make_echo_request(request);

        request[12] ^= 0xff;

        receive(link, request, sizeof request);

        assert(link.captured == 0);
    }

    /// One fragment of `datagram` carrying [offset, offset + length).
    usz make_fragment(u8* out, const u8* datagram, usz offset, usz length, bool more,
                      u16 identification) {
        for (usz index = 0; index < 20; ++index) {
            out[index] = datagram[index];
        }

        put16(out + 2, static_cast<u16>(20 + length));
        put16(out + 4, identification);

        u16 flags = static_cast<u16>((offset / 8) & 0x1fff);

        if (more)
            flags |= 0x2000;

        put16(out + 6, flags);

        for (usz index = 0; index < length; ++index) {
            out[20 + index] = datagram[20 + offset + index];
        }

        refresh_ip_checksum(out);

        return 20 + length;
    }

    void test_receive_reassembles_out_of_order_fragments() {
        u8 request[datagram_size]{};
        u8 first[20 + 16]{};
        u8 second[20 + 24]{};

        capture_link link;

        make_echo_request(request);

        const usz first_length  = make_fragment(first, request, 0, 16, true, 0x4242);
        const usz second_length = make_fragment(second, request, 16, 24, false, 0x4242);

        // The tail alone is an incomplete datagram.
        receive(link, second, second_length);
        assert(link.captured == 0);

        receive(link, first, first_length);

        assert(link.captured == datagram_size);
        assert(link.protocol == astia::net::protocol_id::ipv4);
        assert(link.capture[20] == 0); // echo reply for the whole datagram
        assert(internet_checksum_value(link.capture + 20, datagram_size - 20) == 0);
    }

    void test_receive_reassembly_expires() {
        u8 request[datagram_size]{};
        u8 first[20 + 16]{};
        u8 second[20 + 24]{};

        capture_link link;

        astia::test::timer_reset();

        make_echo_request(request);
        make_fragment(first, request, 0, 16, true, 0x5151);
        make_fragment(second, request, 16, 24, false, 0x5151);

        receive(link, first, sizeof first);
        astia::test::timer_advance(astia::ip::reassembly_table::timeout_ticks + 1);
        receive(link, second, sizeof second);

        assert(link.captured == 0);

        // A fresh set for the same key still completes.
        receive(link, first, sizeof first);
        receive(link, second, sizeof second);

        assert(link.captured == datagram_size);
    }

    void test_receive_rejects_inconsistent_fragments() {
        u8 request[datagram_size]{};
        u8 first[20 + 16]{};
        u8 last[20 + 24]{};

        capture_link link;

        make_echo_request(request);
        make_fragment(first, request, 0, 16, true, 0x6161);
        make_fragment(last, request, 16, 24, false, 0x6161);

        // A non-final fragment whose payload is not a multiple of 8 is
        // malformed and must not enter the table.
        put16(first + 2, 20 + 15);
        refresh_ip_checksum(first);

        receive(link, first, 20 + 15);
        receive(link, last, sizeof last);

        assert(link.captured == 0);
    }

    /// An IGMP datagram (IPv4 + 8-byte message) addressed to `destination`.
    usz make_igmp(u8* packet, u8 type, u32 group, u32 destination) {
        fill_ipv4_header(packet, 28, 2); // IGMP

        packet[8]  = 1; // IGMP travels with TTL 1
        packet[16] = static_cast<u8>(destination >> 24);
        packet[17] = static_cast<u8>(destination >> 16);
        packet[18] = static_cast<u8>(destination >> 8);
        packet[19] = static_cast<u8>(destination);

        refresh_ip_checksum(packet);

        packet[20] = type;
        packet[21] = 0;

        put16(packet + 22, 0);

        packet[24] = static_cast<u8>(group >> 24);
        packet[25] = static_cast<u8>(group >> 16);
        packet[26] = static_cast<u8>(group >> 8);
        packet[27] = static_cast<u8>(group);

        put16(packet + 22, internet_checksum_value(packet + 20, 8));

        return 28;
    }

    void prepare_multicast_link(capture_link& link) {
        link.address = astia::net::address::from_packet(local_mac, 6);

        (void) link.assign_address(astia::net::protocol_id::ipv4,
                                   span<const u8>(our_ip, 4));

        astia::test::timer_reset();
        astia::net::set_multicast_change(igmp_changed);
    }

    void test_igmp_reports_join_and_leave() {
        capture_link link;

        prepare_multicast_link(link);

        const u32 group = 0xef000001u; // 239.0.0.1

        const astia::net::link_ref handle = astia::net::link_ref::of(link);

        assert(astia::net::resolve_link(handle));

        astia::net::protocol_address assigned{};

        assert(link.protocol_address_at(astia::net::protocol_id::ipv4, 0, assigned));
        assert(astia::net::join_multicast(handle, group));
        assert(astia::net::multicast_joined(handle, group));
        assert(astia::net::multicast_any(handle));

        assert(link.protocol == astia::net::protocol_id::ipv4);
        assert(link.captured == 28);
        assert(link.capture[8] == 1); // TTL 1
        assert(link.capture[9] == 2); // IGMP
        assert(get16(link.capture + 16) == 0xef00);
        assert(get16(link.capture + 18) == 0x0001);
        assert(internet_checksum_value(link.capture, 20) == 0);
        assert(link.capture[20] == 0x16); // v2 membership report
        assert(internet_checksum_value(link.capture + 20, 8) == 0);
        assert(get16(link.capture + 24) == 0xef00);
        assert(get16(link.capture + 26) == 0x0001);

        const astia::net::address expected_mac = link.multicast_address(group);

        assert(expected_mac.valid());
        assert(expected_mac.length == 6);
        assert(expected_mac.bytes[0] == 0x01 && expected_mac.bytes[1] == 0x00 &&
               expected_mac.bytes[2] == 0x5e);
        assert(expected_mac.bytes[3] == 0x00 && expected_mac.bytes[4] == 0x00 &&
               expected_mac.bytes[5] == 0x01);

        for (u32 index = 0; index < 6; ++index) {
            assert(link.destination.bytes[index] == expected_mac.bytes[index]);
        }

        link.sends = 0;

        assert(astia::net::leave_multicast(handle, group));
        assert(!astia::net::multicast_joined(handle, group));
        assert(link.sends == 1);
        assert(link.capture[20] == 0x17); // leave group
        assert(get16(link.capture + 16) == 0xe000);
        assert(get16(link.capture + 18) == 0x0002); // all routers

        astia::net::set_multicast_change(nullptr);
    }

    void test_igmp_answers_a_query() {
        capture_link link;

        prepare_multicast_link(link);

        const u32 group = 0xef000002u;

        const astia::net::link_ref handle = astia::net::link_ref::of(link);

        assert(astia::net::join_multicast(handle, group));

        u8 query[28]{};

        make_igmp(query, 0x11, 0, 0xe0000001u); // general query to all hosts

        link.sends = 0;

        receive(link, query, sizeof query);

        assert(link.sends == 1);
        assert(link.capture[20] == 0x16);
        assert(get16(link.capture + 24) == 0xef00);
        assert(get16(link.capture + 26) == 0x0002);

        assert(astia::net::leave_multicast(handle, group));
        astia::net::set_multicast_change(nullptr);
    }

    struct raw_probe final : astia::ip::raw_endpoint {
        astia::u8  protocol = 0;
        int        calls    = 0;
        astia::u32 length   = 0;
        astia::u8  first    = 0;

        bool matches(astia::u8 value) const override {
            return protocol == 0 || protocol == value;
        }

        void enqueue(const astia::ip::ipv4_header&,
                     const astia::net::packet_view& payload) override {
            if (payload.length != 0 && !payload.copy_to(&first, 1))
                return;

            ++calls;
            length = payload.length;
        }
    };

    void test_raw_endpoint_receives_matching_datagrams() {
        u8 request[datagram_size]{};

        capture_link link;
        raw_probe    probe;

        probe.protocol = 1; // ICMP

        assert(astia::ip::register_raw_endpoint(probe));

        make_echo_request(request);

        receive(link, request, sizeof request);

        assert(probe.calls == 1);
        assert(probe.length == datagram_size - 20);
        assert(probe.first == 8); // echo request

        // A protocol the endpoint did not ask for never reaches it.
        probe.protocol = 6; // TCP

        receive(link, request, sizeof request);

        assert(probe.calls == 1);

        astia::ip::unregister_raw_endpoint(probe);
    }

    void receive_arp(capture_link& link, const u8* message, usz length) {
        astia::net::protocol_packet packet{};

        packet.egress         = &link;
        packet.link_source    = astia::net::address::from_packet(peer_mac, 6);
        packet.payload.first  = span<const u8>(message, length);
        packet.payload.length = static_cast<u32>(length);

        arp_handler.receive(packet);
    }

    void test_arp_request_answer() {
        u8 message[28]{};
        u8 zero_hardware[6]{};

        capture_link link;

        link.address = astia::net::address::from_packet(local_mac, 6);

        (void) link.assign_address(astia::net::protocol_id::ipv4,
                                   span<const u8>(our_ip, 4));

        const usz length = make_arp(message, 1, peer_mac, peer_ip, zero_hardware, our_ip);

        receive_arp(link, message, length);

        assert(link.protocol == astia::net::protocol_id::arp);
        assert(link.destination == astia::net::address::from_packet(peer_mac, 6));
        assert(link.captured == length);
        assert(get16(link.capture + 6) == 2); // reply

        const u8* sha = link.capture + 8;
        const u8* spa = sha + 6;
        const u8* tha = spa + 4;
        const u8* tpa = tha + 6;

        for (u32 index = 0; index < 6; ++index) {
            assert(sha[index] == local_mac[index]);
            assert(tha[index] == peer_mac[index]);
        }

        for (u32 index = 0; index < 4; ++index) {
            assert(spa[index] == our_ip[index]);
            assert(tpa[index] == peer_ip[index]);
        }

        astia::net::forget(link);
    }

    void test_arp_reply_learns() {
        u8 message[28]{};

        capture_link link;

        link.address = astia::net::address::from_packet(local_mac, 6);

        (void) link.assign_address(astia::net::protocol_id::ipv4,
                                   span<const u8>(our_ip, 4));

        const usz length = make_arp(message, 2, peer_mac, peer_ip, local_mac, our_ip);

        receive_arp(link, message, length);

        auto operation = astia::net::discover(link, astia::net::protocol_id::ipv4,
                                              span<const u8>(peer_ip, 4));

        operation.resume();

        assert(!operation.failed());
        assert(operation.value() != nullptr);
        assert(*operation.value() == astia::net::address::from_packet(peer_mac, 6));

        astia::net::forget(link);
    }

    void test_arp_discover_request() {
        capture_link link;

        link.address = astia::net::address::from_packet(local_mac, 6);

        (void) link.assign_address(astia::net::protocol_id::ipv4,
                                   span<const u8>(our_ip, 4));

        astia::test::timer_reset();

        assert(astia::net::register_discoverer(arp_discoverer));

        auto operation = astia::net::discover(link, astia::net::protocol_id::ipv4,
                                              span<const u8>(peer_ip, 4));

        operation.resume();

        assert(!operation.done());
        assert(link.protocol == astia::net::protocol_id::arp);
        assert(link.sends == 1);
        assert(get16(link.capture + 6) == 1); // request

        const u8* sha = link.capture + 8;
        const u8* spa = sha + 6;
        const u8* tpa = spa + 4 + 6;

        for (u32 index = 0; index < 6; ++index) {
            assert(sha[index] == local_mac[index]);
        }

        for (u32 index = 0; index < 4; ++index) {
            assert(spa[index] == our_ip[index]);
            assert(tpa[index] == peer_ip[index]);
        }

        for (u32 index = 0; index < 6; ++index) {
            assert(link.destination.bytes[index] == 0xff);
        }

        assert(link.destination.length == 6);

        for (u32 attempt = 0; attempt <= astia::net::discover_max_retransmissions;
             ++attempt) {
            astia::test::timer_advance(astia::net::discover_retry_ms);
        }

        assert(operation.done());
        assert(operation.error() == astia::error_t::etimedout);
        assert(link.sends == 1 + astia::net::discover_max_retransmissions);

        astia::net::unregister_discoverer(arp_discoverer);
        astia::net::forget(link);
    }

    void test_arp_pending_detach_fails() {
        capture_link link;

        link.address = astia::net::address::from_packet(local_mac, 6);

        (void) link.assign_address(astia::net::protocol_id::ipv4,
                                   span<const u8>(our_ip, 4));

        astia::test::timer_reset();

        assert(astia::net::register_discoverer(arp_discoverer));

        const astia::net::link_ref handle = astia::net::link_ref::of(link);

        auto operation = astia::net::discover(handle, astia::net::protocol_id::ipv4,
                                              span<const u8>(peer_ip, 4));

        operation.resume();

        assert(!operation.done());
        assert(link.sends == 1);

        link.invalidate_identity();
        astia::net::forget(handle);

        operation.resume();

        assert(operation.done());
        assert(operation.error() == astia::error_t::enodev);
        assert(link.sends == 1);

        astia::net::unregister_discoverer(arp_discoverer);
    }

    struct capture_pmtu final : astia::net::protocol {
        int                 calls = 0;
        u16                 mtu   = 0;
        astia::net::address source{};
        astia::net::address destination{};

        astia::net::protocol_id id() const override {
            return astia::net::protocol_id::tcp;
        }

        void receive(const astia::net::protocol_packet&) override {}

        void path_mtu(const astia::net::address& from, const astia::net::address& to,
                      u16 value) override {
            ++calls;
            mtu         = value;
            source      = from;
            destination = to;
        }
    };

    struct counting_ipv4 final : astia::net::protocol {
        astia::ip::ipv4_protocol inner{};
        int                      calls = 0;
        u32                      depth = 0;

        astia::net::protocol_id id() const override {
            return astia::net::protocol_id::ipv4;
        }

        void receive(const astia::net::protocol_packet& packet) override {
            ++calls;
            depth = packet.depth;

            inner.receive(packet);
        }
    };

    void test_ipv4_sets_df_for_tcp() {
        capture_link link;

        u8 buffer[64]{};

        astia::net::packet_builder builder(buffer, sizeof buffer);

        astia::net::protocol_tx request{};

        request.egress           = astia::net::link_ref::of(link);
        request.link_destination = astia::net::address::from_packet(source_mac, 6);
        request.source           = astia::net::address::from_address(
            astia::net::address_family::inet, our_ip, 4);
        request.destination = astia::net::address::from_address(
            astia::net::address_family::inet, peer_ip, 4);
        request.upper   = astia::net::protocol_id::tcp;
        request.builder = &builder;

        auto operation = ipv4_handler.send(request);

        while (!operation.done()) {
            assert(operation.resume());
        }

        assert(link.sends == 1);
        assert(link.captured == 20);
        assert(get16(link.capture + 6) == 0x4000);
        assert(internet_checksum_value(link.capture, 20) == 0);
    }

    void test_send_fragments_to_the_mtu() {
        capture_link link;

        link.mtu_value = 100;

        u8 buffer[2048]{};

        astia::net::packet_builder builder(buffer, sizeof buffer);

        constexpr usz payload_length = 400;

        u8* payload = builder.prepend(payload_length);

        assert(payload != nullptr);

        for (usz index = 0; index < payload_length; ++index) {
            payload[index] = static_cast<u8>(index);
        }

        astia::net::protocol_tx request{};

        request.egress           = astia::net::link_ref::of(link);
        request.link_destination = astia::net::address::from_packet(source_mac, 6);
        request.source           = astia::net::address::from_address(
            astia::net::address_family::inet, our_ip, 4);
        request.destination = astia::net::address::from_address(
            astia::net::address_family::inet, peer_ip, 4);
        request.upper   = astia::net::protocol_id::udp;
        request.builder = &builder;

        auto operation = ipv4_handler.send(request);

        while (!operation.done()) {
            assert(operation.resume());
        }

        assert(operation.error() == astia::error_t::enone);

        // (100 - 20) rounded down to a multiple of 8.
        constexpr usz fragment_payload = 80;
        constexpr usz fragments =
            (payload_length + fragment_payload - 1) / fragment_payload;

        assert(link.frame_count == fragments);

        u8  rebuilt[payload_length]{};
        u16 identification = 0;

        for (u32 frame_index = 0; frame_index < fragments; ++frame_index) {
            const u8* frame = link.frames[frame_index];

            const u32 length = link.frame_lengths[frame_index];
            const usz offset = static_cast<usz>(frame_index) * fragment_payload;
            const usz chunk  = length - 20;

            assert(get16(frame + 2) == length);
            assert(internet_checksum_value(frame, 20) == 0);
            assert((get16(frame + 6) & 0x1fff) == offset / 8);

            if (frame_index + 1 == fragments)
                assert((get16(frame + 6) & 0x2000) == 0);
            else
                assert((get16(frame + 6) & 0x2000) != 0);

            if (frame_index == 0)
                identification = get16(frame + 4);
            else
                assert(get16(frame + 4) == identification);

            for (usz index = 0; index < chunk; ++index) {
                rebuilt[offset + index] = frame[20 + index];
            }
        }

        for (usz index = 0; index < payload_length; ++index) {
            assert(rebuilt[index] == static_cast<u8>(index));
        }
    }

    void test_send_tcp_over_mtu_fails() {
        capture_link link;

        link.mtu_value = 100;

        u8 buffer[2048]{};

        astia::net::packet_builder builder(buffer, sizeof buffer);

        assert(builder.prepend(400) != nullptr);

        astia::net::protocol_tx request{};

        request.egress           = astia::net::link_ref::of(link);
        request.link_destination = astia::net::address::from_packet(source_mac, 6);
        request.source           = astia::net::address::from_address(
            astia::net::address_family::inet, our_ip, 4);
        request.destination = astia::net::address::from_address(
            astia::net::address_family::inet, peer_ip, 4);
        request.upper   = astia::net::protocol_id::tcp;
        request.builder = &builder;

        auto operation = ipv4_handler.send(request);

        while (!operation.done()) {
            assert(operation.resume());
        }

        // TCP owns PMTU discovery, so a datagram over the MTU is refused.
        assert(operation.error() == astia::error_t::e2big);
        assert(link.sends == 0);
    }

    void test_icmp_frag_needed_reports_mtu() {
        constexpr usz total = 20 + 8 + 20 + 8;

        u8 datagram[total]{};

        capture_link link;
        capture_pmtu probe;

        assert(astia::net::register_protocol(probe));

        fill_ipv4_header(datagram, total, 1); // ICMP

        datagram[20] = 3; // destination unreachable
        datagram[21] = 4; // fragmentation needed

        put16(datagram + 26, 1400);

        datagram[28] = 0x45; // quoted IPv4 header

        put16(datagram + 30, 40);

        datagram[36] = 64;
        datagram[37] = 6; // TCP

        for (usz index = 0; index < 4; ++index) {
            datagram[40 + index] = our_ip[index];
            datagram[44 + index] = peer_ip[index];
        }

        put16(datagram + 48, 40000); // quoted source port
        put16(datagram + 50, 80);

        put16(datagram + 22, 0);
        put16(datagram + 22, internet_checksum_value(datagram + 20, total - 20));

        receive(link, datagram, total);

        assert(probe.calls == 1);
        assert(probe.mtu == 1400);
        assert(probe.source.bytes[0] == our_ip[0]);
        assert(probe.source.bytes[3] == our_ip[3]);
        assert(probe.destination.bytes[0] == peer_ip[0]);
        assert(probe.destination.bytes[3] == peer_ip[3]);

        astia::net::unregister_protocol(probe);
    }

    void test_nested_ipv4_dispatch() {
        u8 outer[40]{};

        capture_link  link;
        counting_ipv4 probe;

        // Protocol 4 is IP-in-IP: the registered IPv4 protocol is re-entered
        // with the inner datagram.
        astia::net::unregister_protocol(ipv4_handler);
        assert(astia::net::register_protocol(probe));

        fill_ipv4_header(outer, sizeof outer, 4);
        fill_ipv4_header(outer + 20, 20, 4);

        receive(link, outer, sizeof outer);

        assert(probe.calls == 2); // outer + inner IPv4 datagram
        assert(probe.depth == 2);

        astia::net::unregister_protocol(probe);
        assert(astia::net::register_protocol(ipv4_handler));
    }
} // namespace

namespace {
    struct loopback_sink final : astia::net::protocol {
        int        calls  = 0;
        astia::u32 length = 0;
        astia::u8  first  = 0;

        astia::net::protocol_id id() const override {
            return astia::net::protocol_id::ipv4;
        }

        void receive(const astia::net::protocol_packet& packet) override {
            ++calls;
            length = packet.payload.length;

            if (packet.payload.length != 0)
                first = packet.payload.first.data()[0];
        }
    };

    /// Re-injection stress: records every delivered datagram and, for a
    /// "root" datagram, queues a configurable burst of replies from inside
    /// the drain (draining is already true, armed is already false).
    struct burst_sink final : astia::net::protocol {
        static constexpr astia::u32 capacity = 8192;

        astia::net::link* lo     = nullptr;
        astia::u32        fanout = 0;
        astia::u32        received[capacity]{};
        astia::u32        count     = 0;
        astia::u32        rejected  = 0;
        astia::u32*       log       = nullptr;
        astia::u32        log_count = 0;

        astia::net::protocol_id id() const override {
            return astia::net::protocol_id::ipv4;
        }

        static astia::u32 decode(astia::span<const astia::u8> payload) {
            return (static_cast<astia::u32>(payload[0]) << 24) |
                   (static_cast<astia::u32>(payload[1]) << 16) |
                   (static_cast<astia::u32>(payload[2]) << 8) |
                   static_cast<astia::u32>(payload[3]);
        }

        void send_value(astia::u32 value) {
            astia::u8 bytes[4] = {
                static_cast<astia::u8>(value >> 24),
                static_cast<astia::u8>(value >> 16),
                static_cast<astia::u8>(value >> 8),
                static_cast<astia::u8>(value),
            };

            auto sent = lo->send(astia::net::address{}, astia::net::protocol_id::ipv4,
                                 astia::span<const astia::u8>(bytes, sizeof bytes));

            while (!sent.done()) {
                sent.resume();
            }

            if (sent.error() != astia::error_t::enone) {
                ++rejected;

                return;
            }

            assert(log_count < capacity);

            log[log_count++] = value;
        }

        void receive(const astia::net::protocol_packet& packet) override {
            if (packet.payload.length != 4)
                return;

            const astia::u32 value = decode(packet.payload.first);

            assert(count < capacity);

            received[count++] = value;

            // Roots are below the reply range; replies never fan out.
            if (value >= 1000)
                return;

            for (astia::u32 index = 0; index < fanout; ++index)
                send_value(value * 100 + 1000 + index);
        }
    };

    void test_loopback_deferred_bursts() {
        assert(astia::ip::ensure_loopback());

        astia::net::link* lo = astia::ip::loopback_link();

        assert(lo != nullptr);

        burst_sink sink;

        sink.lo = lo;

        static astia::u32 expected[burst_sink::capacity];

        sink.log = expected;

        astia::net::unregister_protocol(ipv4_handler);
        assert(astia::net::register_protocol(sink));

        const astia::u32 depth = astia::ip::loopback_queue_capacity();

        assert(depth >= 4 && depth % 4 == 0);

        astia::u32 roots    = 0;
        astia::u32 rejected = 0;

        // Every cycle queues a few roots from a locked context (so delivery
        // is deferred), then drains.  Replies are queued from inside the
        // drain, filling the queue up to its depth.  The queue is FIFO, so
        // the received stream must equal the accept-order log exactly.
        for (astia::u32 cycle = 0; cycle < 32; ++cycle) {
            const astia::u32 batch = (cycle % 4) + 1;

            sink.fanout = (cycle % (depth / 4)) + 1;

            for (astia::u32 index = 0; index < batch; ++index) {
                const astia::u32 value = ++roots;

                {
                    astia::arch::interrupt_guard guard;
                    astia::u8                    bytes[4] = {
                        static_cast<astia::u8>(value >> 24),
                        static_cast<astia::u8>(value >> 16),
                        static_cast<astia::u8>(value >> 8),
                        static_cast<astia::u8>(value),
                    };

                    auto sent =
                        lo->send(astia::net::address{}, astia::net::protocol_id::ipv4,
                                 astia::span<const astia::u8>(bytes, sizeof bytes));

                    while (!sent.done()) {
                        sent.resume();
                    }

                    assert(sent.error() == astia::error_t::enone);

                    expected[sink.log_count++] = value;
                }
            }

            astia::test::timer_advance(1);

            assert(sink.count == sink.log_count);

            for (astia::u32 index = 0; index < sink.count; ++index) {
                assert(sink.received[index] == expected[index]);
            }

            rejected += sink.rejected;
            sink.rejected  = 0;
            sink.count     = 0;
            sink.log_count = 0;
        }

        astia::net::unregister_protocol(sink);
        assert(astia::net::register_protocol(ipv4_handler));

        // No accepted datagram may be dropped, duplicated or reordered;
        // with a queue deep enough for the burst nothing is refused either.
        assert(rejected == 0);
    }

    void test_loopback() {
        astia::ip::inet_address_helper helper;

        assert(astia::net::register_address_helper(helper));

        assert(astia::ip::ensure_loopback());

        astia::net::link* lo = astia::ip::loopback_link();

        assert(lo != nullptr);
        assert(lo->kind() == astia::net::link_kind::loopback);
        assert(lo->protocol_address_count(astia::net::protocol_id::ipv4) == 1);

        const astia::u8 loopback_bytes[4] = {127, 0, 0, 1};

        const auto loopback_address = astia::net::address::from_address(
            astia::net::address_family::inet, loopback_bytes, sizeof loopback_bytes);

        const auto decision = astia::net::select_route(loopback_address);

        assert(decision.has_value);
        assert(astia::net::resolve_link(decision.value.egress).get() == lo);
        assert(decision.value.next_hop == loopback_address);
        assert(decision.value.source == loopback_address);

        auto resolved = astia::net::discover(
            *lo, astia::net::protocol_id::ipv4,
            astia::span<const astia::u8>(loopback_bytes, sizeof loopback_bytes));

        while (!resolved.done()) {
            assert(resolved.resume());
        }

        assert(resolved.value() != nullptr);
        assert((*resolved.value()).valid());
        assert((*resolved.value()).length == 6);

        loopback_sink sink;

        astia::net::unregister_protocol(ipv4_handler);

        assert(astia::net::register_protocol(sink));

        astia::u8 datagram[28]{};

        datagram[0] = 0x45;

        auto sent = lo->send(astia::net::address{}, astia::net::protocol_id::ipv4,
                             astia::span<const astia::u8>(datagram, sizeof datagram));

        while (!sent.done()) {
            assert(sent.resume());
        }

        assert(sent.error() == astia::error_t::enone);
        assert(sink.calls == 1);
        assert(sink.length == sizeof datagram);
        assert(sink.first == 0x45);

        astia::net::unregister_protocol(sink);

        assert(astia::net::register_protocol(ipv4_handler));

        // ICMP over loopback: the echo request comes back to the raw
        // endpoint and the echo reply the ICMP layer builds follows it.
        raw_probe probe;

        probe.protocol = 1; // ICMP

        assert(astia::ip::register_raw_endpoint(probe));

        u8 echo[datagram_size]{};

        make_echo_request(echo);

        const u8 loopback_ip[4] = {127, 0, 0, 1};

        for (usz index = 0; index < 4; ++index) {
            echo[12 + index] = loopback_ip[index];
            echo[16 + index] = loopback_ip[index];
        }

        refresh_ip_checksum(echo);

        auto echoed = lo->send(astia::net::address{}, astia::net::protocol_id::ipv4,
                               span<const u8>(echo, sizeof echo));

        while (!echoed.done()) {
            assert(echoed.resume());
        }

        assert(probe.calls >= 2);
        assert(probe.first == 0); // the last datagram is the echo reply

        astia::ip::unregister_raw_endpoint(probe);

        astia::net::unregister_address_helper(helper);
        astia::ip::remove_loopback();
    }

    astia::core::task<void> send_all(astia::tcp::connection& value, const u8* data,
                                     usz length) {
        usz offset = 0;

        while (offset < length) {
            const auto sent =
                co_await value.send(span<const u8>(data + offset, length - offset));

            assert(sent.has_value);
            assert(sent.value > 0);

            offset += static_cast<usz>(sent.value);
        }

        co_return astia::error_t::enone;
    }

    astia::core::task<void> receive_all(astia::tcp::connection& value, u8* data,
                                        usz length) {
        usz offset = 0;

        while (offset < length) {
            const auto received =
                co_await value.receive(span<u8>(data + offset, length - offset));

            assert(received.has_value);
            assert(received.value > 0);

            offset += static_cast<usz>(received.value);
        }

        co_return astia::error_t::enone;
    }

    /// Mirrors an ssh userauth exchange: several application-level
    /// request/response round trips over one connection, with each wakeup
    /// running inside the loopback drain.
    astia::core::task<void> session_client(astia::tcp::connection& value, u32 rounds,
                                           u32 length) {
        u8 buffer[1500]{};

        for (u32 round = 0; round < rounds; ++round) {
            // Pipeline several messages before reading, like a KEX or
            // userauth burst; each message is more than one MSS.
            for (u32 message = 0; message < 3; ++message) {
                const u32 base = (round * 3 + message) * length;

                for (u32 index = 0; index < length; ++index) {
                    buffer[index] = static_cast<u8>(base + index + 1);
                }

                co_await send_all(value, buffer, length);
            }

            for (u32 message = 0; message < 3; ++message) {
                const u32 base = (round * 3 + message) * length;

                co_await receive_all(value, buffer, length);

                for (u32 index = 0; index < length; ++index) {
                    assert(buffer[index] == static_cast<u8>((base + index + 1) ^ 0xa5));
                }
            }
        }

        co_return astia::error_t::enone;
    }

    astia::core::task<void> session_server(astia::tcp::connection& value, u32 rounds,
                                           u32 length) {
        u8 buffer[1500]{};

        for (u32 round = 0; round < rounds; ++round) {
            for (u32 message = 0; message < 3; ++message) {
                co_await receive_all(value, buffer, length);

                for (u32 index = 0; index < length; ++index) {
                    buffer[index] = static_cast<u8>(buffer[index] ^ 0xa5);
                }

                co_await send_all(value, buffer, length);
            }
        }

        co_return astia::error_t::enone;
    }

    void test_raw_socket_loopback_notifies_readiness() {
        astia::ip::inet_address_helper helper;

        assert(astia::net::register_address_helper(helper));
        assert(astia::ip::ensure_loopback());

        astia_sockaddr target{};

        target.family  = AF_INET;
        target.len     = 8;
        target.data[2] = 127;
        target.data[3] = 0;
        target.data[4] = 0;
        target.data[5] = 1;

        astia::ip::raw_socket socket(1); // IPPROTO_ICMP

        assert(socket.registered());

        astia::fs::notify_ready_calls  = 0;
        astia::fs::notify_ready_target = nullptr;

        u8 echo[datagram_size]{};

        make_echo_request(echo);

        auto sent =
            socket.sendto(span<const u8>(echo + 20, datagram_size - 20), target);

        while (!sent.done()) {
            assert(sent.resume());
        }

        assert(!sent.failed());
        assert(sent.value() != nullptr);
        assert(*sent.value() == static_cast<astia::i64>(datagram_size - 20));

        // Both the loopback echo request and the ICMP reply reach the raw
        // endpoint; each enqueue must wake a poll waiter parked on it.
        assert(astia::fs::notify_ready_calls == 2);
        assert(astia::fs::notify_ready_target ==
               static_cast<astia::fs::file*>(&socket));

        u8 receive[1500]{};

        for (u32 index = 0; index < 2; ++index) {
            auto received = socket.recvfrom(span<u8>(receive, sizeof receive));

            while (!received.done()) {
                assert(received.resume());
            }

            assert(!received.failed());
            assert(received.value() != nullptr);

            const astia::fs::message& message = *received.value();

            assert(message.length == static_cast<astia::i64>(datagram_size));
            assert(receive[9] == 1); // ICMP
            assert(receive[12] == 127 && receive[15] == 1);
            assert(receive[16] == 127 && receive[19] == 1);
            assert(receive[20] == (index == 0 ? 8 : 0));
            assert(internet_checksum_value(receive + 20, datagram_size - 20) == 0);
            assert(get16(receive + 24) == 0x55aa);
            assert(get16(receive + 26) == 7);
        }

        astia::net::unregister_address_helper(helper);
        astia::ip::remove_loopback();
    }

    void test_tcp_over_loopback() {
        astia::ip::inet_address_helper helper;

        assert(astia::net::register_address_helper(helper));
        assert(astia::ip::ensure_loopback());

        astia::tcp::tcp_protocol tcp;

        assert(astia::net::register_protocol(tcp));

        const u8 loopback_ip[4] = {127, 0, 0, 1};
        const u8 wildcard_ip[4] = {0, 0, 0, 0};

        const auto loopback_address = astia::net::address::from_address(
            astia::net::address_family::inet, loopback_ip, sizeof loopback_ip);

        astia::tcp::endpoint listener_endpoint{};

        listener_endpoint.host = astia::net::address::from_address(
            astia::net::address_family::inet, wildcard_ip, sizeof wildcard_ip);
        listener_endpoint.port = 22;

        auto* listener = tcp.listen(listener_endpoint, 8);

        assert(listener != nullptr);

        const auto decision = astia::net::select_route(loopback_address);

        assert(decision.has_value);
        assert(astia::net::resolve_link(decision.value.egress).get() ==
               astia::ip::loopback_link());

        astia::net::link* lo = astia::ip::loopback_link();

        auto resolved =
            astia::net::discover(*lo, astia::net::protocol_id::ipv4,
                                 astia::span<const u8>(loopback_ip, sizeof loopback_ip));

        while (!resolved.done()) {
            assert(resolved.resume());
        }

        assert(resolved.value() != nullptr);

        astia::tcp::route path{};

        path.egress           = decision.value.egress;
        path.link_destination = *resolved.value();
        path.source           = decision.value.source;
        path.destination      = decision.value.next_hop;

        astia::tcp::endpoint client_endpoint{};
        astia::tcp::endpoint server_endpoint{};

        client_endpoint.host = loopback_address;
        client_endpoint.port = 40000;

        server_endpoint.host = loopback_address;
        server_endpoint.port = 22;

        auto* client = tcp.connect(client_endpoint, server_endpoint, path, true);

        assert(client != nullptr);
        assert(client->state == astia::tcp::connection_state::syn_sent);
        assert(tcp.accept(*listener) == nullptr);

        // The SYN went through the loopback link, which defers delivery out
        // of the sender's locked context.  One timer tick drains the queue.
        astia::test::timer_advance(1);

        assert(client->state == astia::tcp::connection_state::established);

        auto* child = tcp.accept(*listener);

        assert(child != nullptr);
        assert(child->state == astia::tcp::connection_state::established);

        // Data crosses the same path in both directions.
        const u8 payload[3] = {'h', 'i', '!'};

        assert(tcp.try_send(*client, span<const u8>(payload, sizeof payload)) ==
               static_cast<astia::i64>(sizeof payload));

        astia::test::timer_advance(1);

        u8 received[sizeof payload]{};

        assert(tcp.try_receive(*child, span<u8>(received, sizeof received)) ==
               static_cast<astia::i64>(sizeof payload));

        for (usz index = 0; index < sizeof payload; ++index) {
            assert(received[index] == payload[index]);
        }

        // Several request/response round trips with application tasks that
        // are woken from inside the drain, like sshd and the ssh client.
        auto server_app = session_server(*child, 128, 1500);
        auto client_app = session_client(*client, 128, 1500);

        server_app.resume();
        client_app.resume();

        for (u32 spin = 0; spin < 10000 && (!server_app.done() || !client_app.done());
             ++spin) {
            astia::test::timer_advance(1);
        }

        assert(server_app.done());
        assert(client_app.done());

        astia::net::unregister_protocol(tcp);
        astia::net::unregister_address_helper(helper);
    }
} // namespace

int main() {
    astia::ip::icmp_protocol icmp;

    assert(astia::net::register_protocol(ipv4_handler));
    assert(astia::net::register_protocol(icmp));
    assert(astia::net::register_protocol(arp_handler));
    assert(astia::net::register_protocol(igmp_handler));

    test_build_echo_reply();
    test_builder_rejects_invalid();
    test_receive_echo_request();
    test_receive_rejects_truncated_padded_frame();
    test_build_echo_reply_ignores_padding();
    test_receive_ignores_foreign_destination();
    test_unclaimed_protocol_reports_unreachable();
    test_zero_ttl_reports_time_exceeded();
    test_no_error_for_an_icmp_error();
    test_no_error_for_multicast();
    test_receive_rejects_bad_ip_checksum();
    test_receive_reassembles_out_of_order_fragments();
    test_raw_endpoint_receives_matching_datagrams();
    test_receive_reassembly_expires();
    test_receive_rejects_inconsistent_fragments();
    test_ipv4_sets_df_for_tcp();
    test_send_fragments_to_the_mtu();
    test_send_tcp_over_mtu_fails();
    test_icmp_frag_needed_reports_mtu();
    test_nested_ipv4_dispatch();
    test_igmp_reports_join_and_leave();
    test_igmp_answers_a_query();
    test_arp_request_answer();
    test_arp_reply_learns();
    test_arp_discover_request();
    test_arp_pending_detach_fails();
    test_loopback_deferred_bursts();
    test_loopback();
    test_raw_socket_loopback_notifies_readiness();
    test_tcp_over_loopback();

    return 0;
}
