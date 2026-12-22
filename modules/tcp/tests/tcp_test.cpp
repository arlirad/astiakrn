#include <astia/core/task.hpp>
#include <astia/net/link.hpp>
#include <astia/net/protocol.hpp>

#include "../headers/tcp.hpp"
#include "../proto/tcp.hpp"
#include "support/timer_host.hpp"

#include <atomic>
#include <barrier>
#include <cassert>
#include <cstddef>
#include <cstring>
#include <thread>

namespace astia::core {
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
    // No CSPRNG in the host build: the constructor must fall back to the
    // clock-derived material and still give each protocol a distinct ISN.
    bool random_bytes(void*, astia::usz) {
        return false;
    }
} // namespace astia::crypto

namespace {
    using astia::i64;
    using astia::u16;
    using astia::u32;
    using astia::u8;
    using astia::usz;

    astia::tcp::tcp_pseudo_header pseudo_for(const u8* source, const u8* destination,
                                             u16 length) {
        astia::tcp::tcp_pseudo_header pseudo{};

        std::memcpy(pseudo.source, source, 4);
        std::memcpy(pseudo.destination, destination, 4);

        pseudo.length = length;

        return pseudo;
    }

    void test_flags_and_offset() {
        astia::tcp::tcp_header header{};

        header.data_offset_flags = 0x5000;

        assert(header.data_offset() == 20);
        assert(header.flags() == 0);

        header.set_flags(astia::tcp::flag_syn | astia::tcp::flag_ack);

        assert(header.data_offset() == 20);
        assert(header.flags() == (astia::tcp::flag_syn | astia::tcp::flag_ack));

        header.set_flags(astia::tcp::flag_fin);

        assert(header.data_offset() == 20);
        assert(header.flags() == astia::tcp::flag_fin);
    }

    void test_syn_checksum() {
        const u8 source[4]      = {10, 0, 0, 1};
        const u8 destination[4] = {10, 0, 0, 2};

        astia::tcp::tcp_header header{};

        header.source_port       = 1234;
        header.destination_port  = 80;
        header.sequence          = 1;
        header.acknowledgement   = 0;
        header.data_offset_flags = 0x5000;

        header.set_flags(astia::tcp::flag_syn);

        header.window         = 4096;
        header.checksum_value = 0;
        header.urgent         = 0;

        u8 segment[sizeof(astia::tcp::tcp_header)]{};

        std::memcpy(segment, &header, sizeof header);

        const u16 sum =
            astia::tcp::checksum(pseudo_for(source, destination, sizeof segment),
                                 astia::span<const u8>(segment, sizeof segment));

        assert(sum == 0x86bd);

        header.checksum_value = sum;

        std::memcpy(segment, &header, sizeof header);

        assert(astia::tcp::checksum(pseudo_for(source, destination, sizeof segment),
                                    astia::span<const u8>(segment, sizeof segment)) == 0);
    }

    void test_payload_checksum() {
        const u8   source[4]      = {10, 0, 0, 1};
        const u8   destination[4] = {10, 0, 0, 2};
        const char payload[]      = "hello";

        astia::tcp::tcp_header header{};

        header.source_port       = 1234;
        header.destination_port  = 80;
        header.sequence          = 1;
        header.acknowledgement   = 1;
        header.data_offset_flags = 0x5000;

        header.set_flags(astia::tcp::flag_psh | astia::tcp::flag_ack);

        header.window         = 4096;
        header.checksum_value = 0;
        header.urgent         = 0;

        u8 segment[sizeof(astia::tcp::tcp_header) + sizeof payload - 1]{};

        std::memcpy(segment, &header, sizeof header);
        std::memcpy(segment + sizeof header, payload, sizeof payload - 1);

        const u16 length = static_cast<u16>(sizeof segment);
        const u16 sum =
            astia::tcp::checksum(pseudo_for(source, destination, length),
                                 astia::span<const u8>(segment, sizeof segment));

        assert(sum == 0x42cf);

        header.checksum_value = sum;

        std::memcpy(segment, &header, sizeof header);

        assert(astia::tcp::checksum(pseudo_for(source, destination, length),
                                    astia::span<const u8>(segment, sizeof segment)) == 0);
    }
} // namespace

namespace {
    using astia::i64;
    using astia::u16;
    using astia::u32;
    using astia::u8;
    using astia::usz;

    constexpr u8 local_ip[4]  = {10, 0, 0, 2};
    constexpr u8 remote_ip[4] = {10, 0, 0, 1};
    constexpr u8 peer_mac[6]  = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};

    astia::net::address address_of(const u8* bytes) {
        return astia::net::address::from_address(astia::net::address_family::inet, bytes,
                                                 4);
    }

    astia::tcp::endpoint endpoint_of(const u8* address, u16 port) {
        astia::tcp::endpoint value{};

        value.host = address_of(address);
        value.port = port;

        return value;
    }

    usz build_segment(u8* segment, u16 source_port, u16 destination_port, u32 seq,
                      u32 ack, u16 flags, const void* payload, usz payload_length,
                      const u8* source_ip, const u8* destination_ip, u16 window = 4096) {
        astia::tcp::tcp_header header{};

        header.source_port       = source_port;
        header.destination_port  = destination_port;
        header.sequence          = seq;
        header.acknowledgement   = ack;
        header.data_offset_flags = static_cast<u16>(0x5000u | flags);
        header.window            = window;
        header.checksum_value    = 0;
        header.urgent            = 0;

        std::memcpy(segment, &header, sizeof header);

        if (payload_length != 0)
            std::memcpy(segment + sizeof header, payload, payload_length);

        const usz length = sizeof header + payload_length;

        const auto pseudo =
            pseudo_for(source_ip, destination_ip, static_cast<u16>(length));

        header.checksum_value =
            astia::tcp::checksum(pseudo, astia::span<const u8>(segment, length));

        std::memcpy(segment, &header, sizeof header);

        return length;
    }

    void clear_checksum(u8* segment) {
        const u16 zero = 0;

        std::memcpy(segment + offsetof(astia::tcp::tcp_header, checksum_value), &zero,
                    sizeof zero);
    }

    usz build_syn_with_mss(u8* segment, u16 source_port, u16 destination_port, u32 seq,
                           u16 mss, const u8* source_ip, const u8* destination_ip) {
        astia::tcp::tcp_header header{};

        header.source_port       = source_port;
        header.destination_port  = destination_port;
        header.sequence          = seq;
        header.acknowledgement   = 0;
        header.data_offset_flags = 0x6000;

        header.set_flags(astia::tcp::flag_syn);

        header.window         = 4096;
        header.checksum_value = 0;
        header.urgent         = 0;

        std::memcpy(segment, &header, sizeof header);

        segment[sizeof header + 0] = 2;
        segment[sizeof header + 1] = 4;
        segment[sizeof header + 2] = static_cast<u8>(mss >> 8);
        segment[sizeof header + 3] = static_cast<u8>(mss & 0xff);

        const usz length = sizeof header + 4;

        const auto pseudo =
            pseudo_for(source_ip, destination_ip, static_cast<u16>(length));

        header.checksum_value =
            astia::tcp::checksum(pseudo, astia::span<const u8>(segment, length));

        std::memcpy(segment, &header, sizeof header);

        return length;
    }

    struct test_sack_block {
        u32 left  = 0;
        u32 right = 0;
    };

    struct test_options {
        u16             mss          = 0;
        bool            sack         = false;
        bool            window_scale = false;
        u8              ws_shift     = 0;
        bool            timestamp    = false;
        u32             tsval        = 0;
        u32             tsecr        = 0;
        test_sack_block blocks[4]{};
        u8              block_count = 0;
    };

    usz build_segment_with_options(u8* segment, u16 source_port, u16 destination_port,
                                   u32 seq, u32 ack, u16 flags, const void* payload,
                                   usz payload_length, const u8* source_ip,
                                   const u8* destination_ip, u16 window,
                                   const test_options& options) {
        u8  encoded[40]{};
        u32 encoded_length = 0;

        if (options.mss != 0) {
            encoded[encoded_length++] = 2;
            encoded[encoded_length++] = 4;
            encoded[encoded_length++] = static_cast<u8>(options.mss >> 8);
            encoded[encoded_length++] = static_cast<u8>(options.mss & 0xff);
        }

        if (options.window_scale) {
            encoded[encoded_length++] = 3;
            encoded[encoded_length++] = 3;
            encoded[encoded_length++] = options.ws_shift;
        }

        if (options.sack) {
            encoded[encoded_length++] = 4;
            encoded[encoded_length++] = 2;
        }

        if (options.timestamp) {
            encoded[encoded_length++] = 8;
            encoded[encoded_length++] = 10;

            encoded[encoded_length++] = static_cast<u8>(options.tsval >> 24);
            encoded[encoded_length++] = static_cast<u8>(options.tsval >> 16);
            encoded[encoded_length++] = static_cast<u8>(options.tsval >> 8);
            encoded[encoded_length++] = static_cast<u8>(options.tsval);
            encoded[encoded_length++] = static_cast<u8>(options.tsecr >> 24);
            encoded[encoded_length++] = static_cast<u8>(options.tsecr >> 16);
            encoded[encoded_length++] = static_cast<u8>(options.tsecr >> 8);
            encoded[encoded_length++] = static_cast<u8>(options.tsecr);
        }

        if (options.block_count != 0) {
            encoded[encoded_length++] = 5;
            encoded[encoded_length++] = static_cast<u8>(2 + options.block_count * 8);

            for (u8 index = 0; index < options.block_count; ++index) {
                const u32 left  = options.blocks[index].left;
                const u32 right = options.blocks[index].right;

                encoded[encoded_length++] = static_cast<u8>(left >> 24);
                encoded[encoded_length++] = static_cast<u8>(left >> 16);
                encoded[encoded_length++] = static_cast<u8>(left >> 8);
                encoded[encoded_length++] = static_cast<u8>(left);
                encoded[encoded_length++] = static_cast<u8>(right >> 24);
                encoded[encoded_length++] = static_cast<u8>(right >> 16);
                encoded[encoded_length++] = static_cast<u8>(right >> 8);
                encoded[encoded_length++] = static_cast<u8>(right);
            }
        }

        while ((encoded_length % 4) != 0) {
            encoded[encoded_length++] = 1;
        }

        astia::tcp::tcp_header header{};

        header.source_port       = source_port;
        header.destination_port  = destination_port;
        header.sequence          = seq;
        header.acknowledgement   = ack;
        header.data_offset_flags = static_cast<u16>(
            (((sizeof(astia::tcp::tcp_header) + encoded_length) / 4) << 12) | flags);
        header.window         = window;
        header.checksum_value = 0;
        header.urgent         = 0;

        std::memcpy(segment, &header, sizeof header);
        std::memcpy(segment + sizeof header, encoded, encoded_length);

        if (payload_length != 0)
            std::memcpy(segment + sizeof header + encoded_length, payload,
                        payload_length);

        const usz length = sizeof header + encoded_length + payload_length;

        const auto pseudo =
            pseudo_for(source_ip, destination_ip, static_cast<u16>(length));

        header.checksum_value =
            astia::tcp::checksum(pseudo, astia::span<const u8>(segment, length));

        std::memcpy(segment, &header, sizeof header);

        return length;
    }

    u32 read_option_u32(const u8* bytes) {
        return (static_cast<u32>(bytes[0]) << 24) | (static_cast<u32>(bytes[1]) << 16) |
               (static_cast<u32>(bytes[2]) << 8) | bytes[3];
    }

    test_options read_options(const u8* segment, usz length) {
        test_options result{};

        const u32 header_length = (segment[12] >> 4) * 4u;

        u32 offset = sizeof(astia::tcp::tcp_header);

        while (offset + 1 < header_length && offset + 1 < length) {
            const u8 kind = segment[offset];
            if (kind == 0)
                break;

            if (kind == 1) {
                ++offset;

                continue;
            }

            const u8 option_length = segment[offset + 1];

            if (option_length < 2 || offset + option_length > header_length)
                break;

            if (kind == 2 && option_length == 4) {
                result.mss =
                    static_cast<u16>((segment[offset + 2] << 8) | segment[offset + 3]);
            }
            else if (kind == 4 && option_length == 2) {
                result.sack = true;
            }
            else if (kind == 3 && option_length == 3) {
                result.window_scale = true;
                result.ws_shift     = segment[offset + 2] > 14 ? 14 : segment[offset + 2];
            }
            else if (kind == 8 && option_length == 10) {
                result.timestamp = true;
                result.tsval     = read_option_u32(segment + offset + 2);
                result.tsecr     = read_option_u32(segment + offset + 6);
            }
            else if (kind == 5 && option_length >= 10) {
                const u8 count = static_cast<u8>((option_length - 2) / 8);

                for (u8 index = 0; index < count && result.block_count < 4; ++index) {
                    result.blocks[result.block_count].left =
                        read_option_u32(segment + offset + 2 + index * 8);
                    result.blocks[result.block_count].right =
                        read_option_u32(segment + offset + 6 + index * 8);

                    ++result.block_count;
                }
            }

            offset += option_length;
        }

        return result;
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
                                     astia::span<const u8>,
                                     astia::core::cltoken) override {
            co_return astia::error_t::enone;
        }

        void rx(astia::net::packet_view) override {}
    };

    struct sink_ipv4 final : astia::net::protocol {
        std::atomic<u32> sends{0};

        astia::net::protocol_id id() const override {
            return astia::net::protocol_id::ipv4;
        }

        void receive(const astia::net::protocol_packet&) override {}

        astia::core::task<void> send(const astia::net::protocol_tx&) override {
            ++sends;

            co_return astia::error_t::enone;
        }
    };

    struct capture_ipv4 final : astia::net::protocol {
        alignas(8) u8 segment[2048]{};
        u32                 length        = 0;
        u32                 sends         = 0;
        bool                saw_tcp       = false;
        u8                  traffic_class = 0;
        astia::net::address source{};
        astia::net::address destination{};

        astia::net::protocol_id id() const override {
            return astia::net::protocol_id::ipv4;
        }

        void receive(const astia::net::protocol_packet&) override {}

        astia::core::task<void> send(const astia::net::protocol_tx& request) override {
            if (request.builder != nullptr) {
                const auto data = request.builder->data();

                length = data.size() < sizeof segment ? static_cast<u32>(data.size()) : 0;

                for (u32 index = 0; index < length; ++index) {
                    segment[index] = data.data()[index];
                }
            }

            ++sends;
            saw_tcp       = request.upper == astia::net::protocol_id::tcp;
            traffic_class = request.traffic_class;
            traffic_class = request.traffic_class;
            source        = request.source;
            destination   = request.destination;

            co_return astia::error_t::enone;
        }
    };

    void receive(astia::tcp::tcp_protocol& protocol, capture_link& link,
                 const u8* segment, usz length, const u8* source_ip,
                 const u8* destination_ip) {
        astia::net::protocol_packet packet{};

        packet.egress         = &link;
        packet.source         = address_of(source_ip);
        packet.destination    = address_of(destination_ip);
        packet.payload.first  = astia::span<const u8>(segment, length);
        packet.payload.length = static_cast<u32>(length);

        protocol.receive(packet);
    }

    u16 advertised(u32 free_space) {
        return static_cast<u16>(free_space > 65535 ? 65535 : free_space);
    }

    const astia::tcp::tcp_header& last_header(capture_ipv4& ipv4) {
        return *reinterpret_cast<const astia::tcp::tcp_header*>(ipv4.segment);
    }

    astia::tcp::connection* establish(astia::tcp::tcp_protocol& protocol,
                                      capture_link&             link,
                                      astia::tcp::connection&   listener) {
        u8  segment[128]{};
        usz length = build_segment(segment, 40000, 80, 100, 0, astia::tcp::flag_syn,
                                   nullptr, 0, remote_ip, local_ip);

        receive(protocol, link, segment, length, remote_ip, local_ip);

        // A half-open child stays off the accept queue.
        assert(protocol.accept(listener) == nullptr);

        auto* child = protocol.child_for_test(listener);

        assert(child != nullptr);
        assert(child->state == astia::tcp::connection_state::syn_received);

        length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_nxt,
                               astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

        receive(protocol, link, segment, length, remote_ip, local_ip);

        assert(child->state == astia::tcp::connection_state::established);
        assert(protocol.accept(listener) == child);

        return child;
    }

    void deliver(astia::tcp::tcp_protocol& protocol, capture_link& link,
                 astia::tcp::connection& value, u32 seq, const u8* payload, u32 length) {
        u8        segment[2048]{};
        const usz segment_length =
            build_segment(segment, 40000, 80, seq, value.snd_una,
                          astia::tcp::flag_psh | astia::tcp::flag_ack, payload, length,
                          remote_ip, local_ip);

        receive(protocol, link, segment, segment_length, remote_ip, local_ip);
    }

    void test_passive_handshake_and_data() {
        astia::tcp::tcp_protocol protocol;
        capture_ipv4             ipv4;
        capture_link             link;

        assert(astia::net::register_protocol(protocol));
        assert(astia::net::register_protocol(ipv4));

        auto* listener = protocol.listen(endpoint_of(local_ip, 80));

        assert(listener != nullptr);

        u8  segment[128]{};
        usz length = build_segment(segment, 40000, 80, 100, 0, astia::tcp::flag_syn,
                                   nullptr, 0, remote_ip, local_ip);

        receive(protocol, link, segment, length, remote_ip, local_ip);

        // The half-open child is not acceptable: handing it out lets the
        // session close the handshake before the final ACK arrives.
        assert(protocol.accept(*listener) == nullptr);

        auto* child = protocol.child_for_test(*listener);

        assert(child != nullptr);
        assert(child->state == astia::tcp::connection_state::syn_received);

        assert(ipv4.saw_tcp);
        assert((last_header(ipv4).flags() & astia::tcp::flag_syn) != 0);
        assert((last_header(ipv4).flags() & astia::tcp::flag_ack) != 0);
        assert(static_cast<u32>(last_header(ipv4).acknowledgement) == 101);

        length = build_segment(segment, 40000, 80, 101, child->snd_nxt,
                               astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

        receive(protocol, link, segment, length, remote_ip, local_ip);

        assert(child->state == astia::tcp::connection_state::established);
        assert(protocol.accept(*listener) == child);

        const char payload[] = "hello";

        length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_una,
                               astia::tcp::flag_psh | astia::tcp::flag_ack, payload, 5,
                               remote_ip, local_ip);

        receive(protocol, link, segment, length, remote_ip, local_ip);

        astia::test::timer_advance(astia::tcp::connection::delayed_ack_ticks);

        assert(child->buffered() == 5);
        assert(static_cast<u32>(last_header(ipv4).acknowledgement) == 106);

        u8  output[8]{};
        i64 received =
            protocol.try_receive(*child, astia::span<u8>(output, sizeof output));

        assert(received == 5);
        assert(std::memcmp(output, "hello", 5) == 0);

        length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_una,
                               astia::tcp::flag_fin | astia::tcp::flag_ack, nullptr, 0,
                               remote_ip, local_ip);

        receive(protocol, link, segment, length, remote_ip, local_ip);

        assert(child->state == astia::tcp::connection_state::close_wait);

        astia::net::unregister_protocol(ipv4);
        astia::net::unregister_protocol(protocol);
    }

    void test_peek_and_readiness_notifier() {
        astia::tcp::tcp_protocol protocol;
        capture_ipv4             ipv4;
        capture_link             link;

        assert(astia::net::register_protocol(protocol));
        assert(astia::net::register_protocol(ipv4));

        auto* listener = protocol.listen(endpoint_of(local_ip, 80));

        assert(listener != nullptr);

        auto* child = establish(protocol, link, *listener);

        assert(child != nullptr);

        static u32 ready_calls;

        ready_calls = 0;

        // This is the callback the socket adapter installs so poll()/select()
        // parked on the AIO ring wake when the connection makes progress.
        child->ready_notifier = [](void*) { ++ready_calls; };
        child->ready_context  = child;

        const char payload[] = "hello";

        deliver(protocol, link, *child, child->rcv_nxt,
                reinterpret_cast<const u8*>(payload), 5);

        assert(child->buffered() == 5);
        assert(ready_calls != 0);

        u8  output[8]{};
        i64 peeked = protocol.try_peek(*child, astia::span<u8>(output, sizeof output));

        assert(peeked == 5);
        assert(std::memcmp(output, "hello", 5) == 0);

        // A peek must not consume: a second peek sees the same bytes.
        std::memset(output, 0, sizeof output);

        peeked = protocol.try_peek(*child, astia::span<u8>(output, sizeof output));

        assert(peeked == 5);
        assert(std::memcmp(output, "hello", 5) == 0);
        assert(child->buffered() == 5);

        std::memset(output, 0, sizeof output);

        const i64 received =
            protocol.try_receive(*child, astia::span<u8>(output, sizeof output));

        assert(received == 5);
        assert(std::memcmp(output, "hello", 5) == 0);
        assert(child->buffered() == 0);

        // A data-free FIN is still a readiness change: a poller parked for
        // EOF has no bytes to observe.
        const u32 before_close = ready_calls;

        u8        segment[128]{};
        const usz length = build_segment(
            segment, 40000, 80, child->rcv_nxt, child->snd_una,
            astia::tcp::flag_fin | astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

        receive(protocol, link, segment, length, remote_ip, local_ip);

        assert(child->state == astia::tcp::connection_state::close_wait);
        assert(ready_calls > before_close);

        astia::net::unregister_protocol(ipv4);
        astia::net::unregister_protocol(protocol);
    }

    void test_active_handshake() {
        astia::tcp::tcp_protocol protocol;
        capture_ipv4             ipv4;
        capture_link             link;

        assert(astia::net::register_protocol(protocol));
        assert(astia::net::register_protocol(ipv4));

        astia::tcp::route path{};

        path.egress           = astia::net::link_ref::of(link);
        path.link_destination = astia::net::address::from_packet(peer_mac, 6);
        path.source           = address_of(local_ip);
        path.destination      = address_of(remote_ip);

        auto* value = protocol.connect(endpoint_of(local_ip, 40000),
                                       endpoint_of(remote_ip, 80), path);

        assert(value != nullptr);
        assert(value->state == astia::tcp::connection_state::syn_sent);
        assert((last_header(ipv4).flags() & astia::tcp::flag_syn) != 0);

        u8  segment[128]{};
        usz length = build_segment(segment, 80, 40000, 500, value->snd_nxt,
                                   astia::tcp::flag_syn | astia::tcp::flag_ack, nullptr,
                                   0, remote_ip, local_ip);

        receive(protocol, link, segment, length, remote_ip, local_ip);

        assert(value->state == astia::tcp::connection_state::established);
        assert(value->rcv_nxt == 501);
        assert((last_header(ipv4).flags() & astia::tcp::flag_ack) != 0);
        assert(static_cast<u32>(last_header(ipv4).acknowledgement) == 501);

        astia::net::unregister_protocol(ipv4);
        astia::net::unregister_protocol(protocol);
    }

    void test_bad_checksum_is_dropped() {
        astia::tcp::tcp_protocol protocol;
        capture_ipv4             ipv4;
        capture_link             link;

        assert(astia::net::register_protocol(protocol));
        assert(astia::net::register_protocol(ipv4));

        auto* listener = protocol.listen(endpoint_of(local_ip, 80));

        assert(listener != nullptr);

        u8  segment[64]{};
        usz length = build_segment(segment, 40000, 80, 100, 0, astia::tcp::flag_syn,
                                   nullptr, 0, remote_ip, local_ip);

        segment[0] ^= 0xff;

        receive(protocol, link, segment, length, remote_ip, local_ip);

        assert(protocol.accept(*listener) == nullptr);
        assert(ipv4.sends == 0);

        astia::net::unregister_protocol(ipv4);
        astia::net::unregister_protocol(protocol);
    }

    void test_zero_checksum_is_dropped() {
        astia::tcp::tcp_protocol protocol;
        capture_ipv4             ipv4;
        capture_link             link;

        assert(astia::net::register_protocol(protocol));
        assert(astia::net::register_protocol(ipv4));

        auto* listener = protocol.listen(endpoint_of(local_ip, 80));

        assert(listener != nullptr);

        u8  segment[64]{};
        usz length = build_segment(segment, 40000, 80, 100, 0, astia::tcp::flag_syn,
                                   nullptr, 0, remote_ip, local_ip);

        clear_checksum(segment);

        assert(astia::tcp::checksum(
                   pseudo_for(remote_ip, local_ip, static_cast<u16>(length)),
                   astia::span<const u8>(segment, length)) != 0);

        receive(protocol, link, segment, length, remote_ip, local_ip);

        assert(protocol.accept(*listener) == nullptr);
        assert(ipv4.sends == 0);

        astia::net::unregister_protocol(ipv4);
        astia::net::unregister_protocol(protocol);
    }

    void test_valid_checksum_and_odd_payload_accepted() {
        astia::tcp::tcp_protocol protocol;
        capture_ipv4             ipv4;
        capture_link             link;

        assert(astia::net::register_protocol(protocol));
        assert(astia::net::register_protocol(ipv4));

        auto* listener = protocol.listen(endpoint_of(local_ip, 80));

        assert(listener != nullptr);

        auto* child = establish(protocol, link, *listener);

        const u8 payload[] = {'h', 'e', 'l', 'l', 'o'};

        deliver(protocol, link, *child, child->rcv_nxt, payload, sizeof payload);

        assert(child->buffered() == sizeof payload);

        astia::net::unregister_protocol(ipv4);
        astia::net::unregister_protocol(protocol);
    }

    void test_truncated_segment_is_dropped() {
        astia::tcp::tcp_protocol protocol;
        capture_ipv4             ipv4;
        capture_link             link;

        assert(astia::net::register_protocol(protocol));
        assert(astia::net::register_protocol(ipv4));

        auto* listener = protocol.listen(endpoint_of(local_ip, 80));

        assert(listener != nullptr);

        test_options options{};

        options.mss = 1460;

        u8  segment[64]{};
        usz length =
            build_segment_with_options(segment, 40000, 80, 100, 0, astia::tcp::flag_syn,
                                       nullptr, 0, remote_ip, local_ip, 4096, options);

        assert(length == 24);

        receive(protocol, link, segment, length - 4, remote_ip, local_ip);

        assert(protocol.accept(*listener) == nullptr);
        assert(ipv4.sends == 0);

        astia::net::unregister_protocol(ipv4);
        astia::net::unregister_protocol(protocol);
    }
} // namespace

void test_connect_wait() {
    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    auto* value =
        protocol.connect(endpoint_of(local_ip, 40000), endpoint_of(remote_ip, 80), path);

    assert(value != nullptr);

    auto wait = value->wait_established();

    assert(wait.resume());
    assert(!wait.done());

    u8  segment[64]{};
    usz length = build_segment(segment, 80, 40000, 500, value->snd_nxt,
                               astia::tcp::flag_syn | astia::tcp::flag_ack, nullptr, 0,
                               remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    while (!wait.done()) {
        assert(wait.resume());
    }

    assert(wait.value() != nullptr);
    assert(*wait.value() == 0);
    assert(value->state == astia::tcp::connection_state::established);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_accept_and_receive() {
    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto accepted = listener->accept();

    assert(accepted.resume());
    assert(!accepted.done());

    u8  segment[128]{};
    usz length = build_segment(segment, 40000, 80, 100, 0, astia::tcp::flag_syn, nullptr,
                               0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    // The half-open child does not complete accept().
    assert(accepted.resume());
    assert(!accepted.done());

    const u32 child_isn = static_cast<u32>(last_header(ipv4).sequence);

    length = build_segment(segment, 40000, 80, 101, child_isn + 1, astia::tcp::flag_ack,
                           nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    while (!accepted.done()) {
        assert(accepted.resume());
    }

    assert(accepted.value() != nullptr);
    assert(*accepted.value() != nullptr);

    auto* child = *accepted.value();

    assert(child->state == astia::tcp::connection_state::established);

    u8 output[8]{};

    auto receive_task = child->receive(astia::span<u8>(output, sizeof output));

    assert(receive_task.resume());
    assert(!receive_task.done());

    length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_una,
                           astia::tcp::flag_psh | astia::tcp::flag_ack, "async", 5,
                           remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    while (!receive_task.done()) {
        assert(receive_task.resume());
    }

    assert(receive_task.value() != nullptr);
    assert(*receive_task.value() == 5);
    assert(std::memcmp(output, "async", 5) == 0);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_receive_timeout() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    auto* value =
        protocol.connect(endpoint_of(local_ip, 40000), endpoint_of(remote_ip, 80), path);

    assert(value != nullptr);

    u8  segment[64]{};
    usz length = build_segment(segment, 80, 40000, 500, value->snd_nxt,
                               astia::tcp::flag_syn | astia::tcp::flag_ack, nullptr, 0,
                               remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->state == astia::tcp::connection_state::established);

    u8 buffer[8]{};

    auto pending = value->receive(astia::span<u8>(buffer, sizeof buffer), {}, 100);

    assert(pending.resume());
    assert(!pending.done());

    astia::test::timer_advance(100);

    while (!pending.done()) {
        assert(pending.resume());
    }

    assert(pending.value() != nullptr);
    assert(*pending.value() == -EAGAIN);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_reset_sends_rst() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    auto* value =
        protocol.connect(endpoint_of(local_ip, 40000), endpoint_of(remote_ip, 80), path);

    assert(value != nullptr);

    u8  segment[64]{};
    usz length = build_segment(segment, 80, 40000, 500, value->snd_nxt,
                               astia::tcp::flag_syn | astia::tcp::flag_ack, nullptr, 0,
                               remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->state == astia::tcp::connection_state::established);

    protocol.reset(*value);

    assert((last_header(ipv4).flags() & astia::tcp::flag_rst) != 0);
    assert(value->state == astia::tcp::connection_state::closed);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_retransmit_syn_and_data() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    auto* value =
        protocol.connect(endpoint_of(local_ip, 40000), endpoint_of(remote_ip, 80), path);

    assert(value != nullptr);

    const u32 syn_sends = ipv4.sends;
    const u32 syn_seq   = static_cast<u32>(last_header(ipv4).sequence);

    astia::test::timer_advance(1000);

    assert(ipv4.sends == syn_sends + 1);
    assert((last_header(ipv4).flags() & astia::tcp::flag_syn) != 0);
    assert(static_cast<u32>(last_header(ipv4).sequence) == syn_seq);

    u8  segment[128]{};
    usz length = build_segment(segment, 80, 40000, 500, value->snd_nxt,
                               astia::tcp::flag_syn | astia::tcp::flag_ack, nullptr, 0,
                               remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    const u32 acked_sends = ipv4.sends;

    astia::test::timer_advance(5000);

    assert(ipv4.sends == acked_sends);

    const u8  payload[] = {'a', 'b', 'c'};
    const i64 sent =
        protocol.try_send(*value, astia::span<const u8>(payload, sizeof payload));

    assert(sent == 3);

    const u32 data_sends = ipv4.sends;
    const u32 data_seq   = static_cast<u32>(last_header(ipv4).sequence);

    // The SYN timeout above forced the RTO to at least 3 s (RFC 6298, 5.7).
    astia::test::timer_advance(2999);

    assert(ipv4.sends == data_sends);

    astia::test::timer_advance(1);

    assert(ipv4.sends == data_sends + 1);
    assert(static_cast<u32>(last_header(ipv4).sequence) == data_seq);
    assert((last_header(ipv4).flags() & astia::tcp::flag_psh) != 0);

    length = build_segment(segment, 80, 40000, value->rcv_nxt, value->snd_nxt,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    const u32 finished_sends = ipv4.sends;

    astia::test::timer_advance(5000);

    assert(ipv4.sends == finished_sends);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_active_close() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    auto* value =
        protocol.connect(endpoint_of(local_ip, 40000), endpoint_of(remote_ip, 80), path);

    assert(value != nullptr);

    u8  segment[64]{};
    usz length = build_segment(segment, 80, 40000, 500, value->snd_nxt,
                               astia::tcp::flag_syn | astia::tcp::flag_ack, nullptr, 0,
                               remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->state == astia::tcp::connection_state::established);

    const u32 fin_sequence = value->snd_nxt;

    protocol.close(*value);

    assert(value->state == astia::tcp::connection_state::fin_wait_1);
    assert(value->snd_nxt == fin_sequence + 1);
    assert((last_header(ipv4).flags() & astia::tcp::flag_fin) != 0);

    length = build_segment(segment, 80, 40000, value->rcv_nxt, value->snd_nxt,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->state == astia::tcp::connection_state::fin_wait_2);

    length = build_segment(segment, 80, 40000, value->rcv_nxt, value->snd_nxt,
                           astia::tcp::flag_fin | astia::tcp::flag_ack, nullptr, 0,
                           remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->state == astia::tcp::connection_state::time_wait);
    assert(static_cast<u32>(last_header(ipv4).acknowledgement) == value->rcv_nxt);

    // A duplicate ACK restarts the 2MSL timer instead of releasing the TCB.
    length = build_segment(segment, 80, 40000, value->rcv_nxt, value->snd_nxt,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->used);
    assert(value->state == astia::tcp::connection_state::time_wait);

    astia::test::timer_advance(astia::tcp::connection::time_wait_ticks - 1);

    assert(value->used);

    astia::test::timer_advance(1);

    assert(!value->used);
    assert(value->state == astia::tcp::connection_state::closed);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_reuse_address() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    // An actively closed client leaves a TIME_WAIT TCB on its local port,
    // carrying the SO_REUSEADDR of the socket that created it.
    auto* value = protocol.connect(endpoint_of(local_ip, 40000),
                                   endpoint_of(remote_ip, 80), path, true);

    assert(value != nullptr);

    u8  segment[64]{};
    usz length = build_segment(segment, 80, 40000, 500, value->snd_nxt,
                               astia::tcp::flag_syn | astia::tcp::flag_ack, nullptr, 0,
                               remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->state == astia::tcp::connection_state::established);

    protocol.close(*value);

    length = build_segment(segment, 80, 40000, value->rcv_nxt, value->snd_nxt,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->state == astia::tcp::connection_state::fin_wait_2);

    length = build_segment(segment, 80, 40000, value->rcv_nxt, value->snd_nxt,
                           astia::tcp::flag_fin | astia::tcp::flag_ack, nullptr, 0,
                           remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->state == astia::tcp::connection_state::time_wait);

    // TIME_WAIT frees the port only when the old TCB and the new binding
    // both carry SO_REUSEADDR.
    assert(protocol.port_in_use(endpoint_of(local_ip, 40000), false));
    assert(!protocol.port_in_use(endpoint_of(local_ip, 40000), true));

    assert(protocol.listen(endpoint_of(local_ip, 40000), 8, false) == nullptr);

    astia::tcp::connection* listener =
        protocol.listen(endpoint_of(local_ip, 40000), 8, true);

    assert(listener != nullptr);

    // A listener owns its port even when the option is set.
    assert(protocol.listen(endpoint_of(local_ip, 40000), 8, true) == nullptr);

    // A repeated listen on the same socket only updates the backlog.
    assert(protocol.listen(endpoint_of(local_ip, 40000), 16, true, listener) == listener);
    assert(listener->backlog == 16);

    // Different specific addresses are different bindings; the wildcard
    // covers every address and therefore conflicts.
    assert(protocol.listen(endpoint_of(remote_ip, 40000), 8, false) != nullptr);

    const u8 any_ip[4] = {0, 0, 0, 0};

    assert(protocol.listen(endpoint_of(any_ip, 40000), 8, false) == nullptr);
    assert(protocol.listen(endpoint_of(any_ip, 40000), 8, true) == nullptr);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_out_of_order_reassembly() {
    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    u8  segment[128]{};
    usz length = build_segment(segment, 40000, 80, 100, 0, astia::tcp::flag_syn, nullptr,
                               0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    auto* child = protocol.child_for_test(*listener);

    assert(child != nullptr);

    length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_nxt,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(child->state == astia::tcp::connection_state::established);

    const u32 base = child->rcv_nxt;

    length = build_segment(segment, 40000, 80, base + 5, child->snd_una,
                           astia::tcp::flag_psh | astia::tcp::flag_ack, "world", 5,
                           remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(child->buffered() == 0);
    assert(static_cast<u32>(last_header(ipv4).acknowledgement) == base);

    length = build_segment(segment, 40000, 80, base, child->snd_una,
                           astia::tcp::flag_psh | astia::tcp::flag_ack, "hello", 5,
                           remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    astia::test::timer_advance(astia::tcp::connection::delayed_ack_ticks);

    assert(child->buffered() == 10);
    assert(static_cast<u32>(last_header(ipv4).acknowledgement) == base + 10);
    assert(last_header(ipv4).window ==
           advertised(astia::tcp::connection::rx_capacity - 10));

    u8  output[16]{};
    i64 received = protocol.try_receive(*child, astia::span<u8>(output, sizeof output));

    assert(received == 10);
    assert(std::memcmp(output, "helloworld", 10) == 0);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_receive_queue_overflow() {
    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto* child = establish(protocol, link, *listener);

    constexpr u32 capacity = astia::tcp::connection::rx_capacity;

    u8 expected[capacity]{};

    for (u32 index = 0; index < capacity; ++index) {
        expected[index] = static_cast<u8>(index & 0xff);
    }

    for (u32 offset = 0; offset < capacity;) {
        const u32 chunk =
            capacity - offset < 1400 ? capacity - offset : static_cast<u32>(1400);

        deliver(protocol, link, *child, child->rcv_nxt, expected + offset, chunk);

        offset += chunk;
    }

    assert(child->buffered() == capacity);
    assert(last_header(ipv4).window == 0);

    const u32 accepted_nxt = child->rcv_nxt;
    const u32 accepted_ack = static_cast<u32>(last_header(ipv4).acknowledgement);

    assert(accepted_ack == accepted_nxt);

    u8 extra[1400]{};

    std::memset(extra, 0xee, sizeof extra);

    deliver(protocol, link, *child, child->rcv_nxt, extra, sizeof extra);

    assert(child->buffered() == capacity);
    assert(child->rcv_nxt == accepted_nxt);
    assert(static_cast<u32>(last_header(ipv4).acknowledgement) == accepted_nxt);
    assert(last_header(ipv4).window == 0);

    u8  drained[capacity]{};
    i64 received = protocol.try_receive(*child, astia::span<u8>(drained, sizeof drained));

    assert(received == static_cast<i64>(capacity));
    assert(child->buffered() == 0);

    for (u32 index = 0; index < capacity; ++index) {
        assert(drained[index] == expected[index]);
    }

    assert(protocol.try_receive(*child, astia::span<u8>(drained, sizeof drained)) ==
           -EAGAIN);

    deliver(protocol, link, *child, child->rcv_nxt, extra, sizeof extra);

    astia::test::timer_advance(astia::tcp::connection::delayed_ack_ticks);

    assert(child->buffered() == sizeof extra);
    assert(child->rcv_nxt == accepted_nxt + sizeof extra);
    assert(static_cast<u32>(last_header(ipv4).acknowledgement) == child->rcv_nxt);
    assert(last_header(ipv4).window ==
           advertised(capacity - static_cast<u32>(sizeof extra)));

    received = protocol.try_receive(*child, astia::span<u8>(drained, sizeof extra));

    assert(received == static_cast<i64>(sizeof extra));
    assert(drained[0] == 0xee);
    assert(drained[sizeof extra - 1] == 0xee);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_receive_queue_partial_window() {
    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto* child = establish(protocol, link, *listener);

    constexpr u32 capacity = astia::tcp::connection::rx_capacity;
    constexpr u32 queued   = capacity - 1000;

    u8 expected[capacity]{};

    for (u32 index = 0; index < capacity; ++index) {
        expected[index] = static_cast<u8>(index & 0xff);
    }

    for (u32 offset = 0; offset < queued;) {
        const u32 chunk =
            queued - offset < 1400 ? queued - offset : static_cast<u32>(1400);

        deliver(protocol, link, *child, child->rcv_nxt, expected + offset, chunk);

        offset += chunk;
    }

    astia::test::timer_advance(astia::tcp::connection::delayed_ack_ticks);

    assert(child->buffered() == queued);
    assert(last_header(ipv4).window == capacity - queued);

    const u32 base = child->rcv_nxt;

    u8 extra[1400]{};

    std::memset(extra, 0xee, sizeof extra);

    deliver(protocol, link, *child, child->rcv_nxt, extra, sizeof extra);

    constexpr u32 partial = capacity - queued;

    assert(child->buffered() == capacity);
    assert(child->rcv_nxt == base + partial);
    assert(static_cast<u32>(last_header(ipv4).acknowledgement) == base + partial);
    assert(last_header(ipv4).window == 0);

    u8  drained[capacity]{};
    i64 received = protocol.try_receive(*child, astia::span<u8>(drained, sizeof drained));

    assert(received == static_cast<i64>(capacity));

    for (u32 index = 0; index < queued; ++index) {
        assert(drained[index] == expected[index]);
    }

    for (u32 index = queued; index < capacity; ++index) {
        assert(drained[index] == 0xee);
    }

    const u32 remaining = static_cast<u32>(sizeof extra) - partial;

    deliver(protocol, link, *child, child->rcv_nxt, extra + partial, remaining);

    astia::test::timer_advance(astia::tcp::connection::delayed_ack_ticks);

    assert(child->buffered() == remaining);
    assert(static_cast<u32>(last_header(ipv4).acknowledgement) == child->rcv_nxt);
    assert(last_header(ipv4).window == advertised(capacity - remaining));

    received = protocol.try_receive(*child, astia::span<u8>(drained, sizeof drained));

    assert(received == static_cast<i64>(remaining));

    for (u32 index = 0; index < remaining; ++index) {
        assert(drained[index] == 0xee);
    }

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_receive_ring_concurrent() {
    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto* child = establish(protocol, link, *listener);

    constexpr u32 capacity = astia::tcp::connection::rx_capacity;
    constexpr u32 total    = capacity * 16;

    u8 expected[total]{};

    for (u32 index = 0; index < total; ++index) {
        expected[index] = static_cast<u8>((index * 31u + 7u) & 0xffu);
    }

    const u32 base = child->rcv_nxt;

    std::atomic<bool> failed{false};
    std::atomic<u32>  consumed{0};
    std::barrier<>    start(2);

    std::thread producer([&] {
        start.arrive_and_wait();

        while (true) {
            const u32 accepted = child->rcv_nxt - base;
            if (accepted == total)
                break;

            const u32 remaining = total - accepted;
            const u32 chunk     = remaining < 1400 ? remaining : 1400;

            deliver(protocol, link, *child, child->rcv_nxt, expected + accepted, chunk);

            if (child->rcv_nxt == base + accepted)
                std::this_thread::yield();
        }
    });

    std::thread consumer([&] {
        start.arrive_and_wait();

        u8  buffer[257];
        u32 offset = 0;

        while (offset < total) {
            const i64 received =
                protocol.try_receive(*child, astia::span<u8>(buffer, sizeof buffer));

            if (received == -EAGAIN) {
                std::this_thread::yield();

                continue;
            }

            if (received <= 0 ||
                std::memcmp(buffer, expected + offset, static_cast<usz>(received)) != 0)
                failed.store(true);

            if (received > 0)
                offset += static_cast<u32>(received);
        }

        consumed.store(offset);
    });

    producer.join();
    consumer.join();

    assert(!failed.load());
    assert(consumed.load() == total);
    assert(child->buffered() == 0);
    assert(child->rx_space() == capacity);
    assert(child->rcv_nxt == base + total);
    assert(static_cast<u32>(last_header(ipv4).acknowledgement) == child->rcv_nxt);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_receive_wakeup_not_lost() {
    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto* child = establish(protocol, link, *listener);

    for (u32 iteration = 0; iteration < 64; ++iteration) {
        const u8 payload[4] = {static_cast<u8>(iteration), static_cast<u8>(iteration + 1),
                               static_cast<u8>(iteration + 2),
                               static_cast<u8>(iteration + 3)};

        u8 output[4]{};

        auto receive_task = child->receive(astia::span<u8>(output, sizeof output));

        if ((iteration & 1u) == 0) {
            assert(receive_task.resume());
            assert(!receive_task.done());
        }

        deliver(protocol, link, *child, child->rcv_nxt, payload, sizeof payload);

        while (!receive_task.done()) {
            assert(receive_task.resume());
        }

        assert(receive_task.value() != nullptr);
        assert(*receive_task.value() == static_cast<i64>(sizeof payload));
        assert(std::memcmp(output, payload, sizeof payload) == 0);
        assert(child->buffered() == 0);
    }

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_reset_unknown_and_rst_abort() {
    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    u8  segment[64]{};
    usz length = build_segment(segment, 40000, 9999, 100, 0, astia::tcp::flag_syn,
                               nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert((last_header(ipv4).flags() & astia::tcp::flag_rst) != 0);
    assert((last_header(ipv4).flags() & astia::tcp::flag_ack) != 0);
    assert(static_cast<u32>(last_header(ipv4).acknowledgement) == 101);

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    auto* value =
        protocol.connect(endpoint_of(local_ip, 40000), endpoint_of(remote_ip, 80), path);

    assert(value != nullptr);

    length = build_segment(segment, 80, 40000, 500, value->snd_nxt,
                           astia::tcp::flag_syn | astia::tcp::flag_ack, nullptr, 0,
                           remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->state == astia::tcp::connection_state::established);

    length = build_segment(segment, 80, 40000, value->rcv_nxt, value->snd_nxt,
                           astia::tcp::flag_rst, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(!value->used);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_mss_negotiation() {
    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    u8  segment[128]{};
    usz length = build_syn_with_mss(segment, 40000, 80, 100, 536, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    auto* child = protocol.child_for_test(*listener);

    assert(child != nullptr);
    assert(child->peer_mss == 536);
    assert(ipv4.length == 28);
    assert(ipv4.segment[20] == 2);
    assert(ipv4.segment[21] == 4);
    assert(ipv4.segment[22] == 0x05);
    assert(ipv4.segment[23] == 0x78);
    assert(ipv4.segment[24] == 4);
    assert(ipv4.segment[25] == 2);

    length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_nxt,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(child->state == astia::tcp::connection_state::established);

    u8 payload[1000]{};

    for (usz index = 0; index < sizeof payload; ++index) {
        payload[index] = static_cast<u8>(index);
    }

    const u32 before = ipv4.sends;

    const i64 sent =
        protocol.try_send(*child, astia::span<const u8>(payload, sizeof payload));

    assert(sent == 1000);
    assert(ipv4.sends == before + 2);
    assert(ipv4.length == 20 + 464);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_peer_window_blocks_send() {
    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    u8  segment[128]{};
    usz length = build_segment(segment, 40000, 80, 100, 0, astia::tcp::flag_syn, nullptr,
                               0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    auto* child = protocol.child_for_test(*listener);

    assert(child != nullptr);

    length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_nxt,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(child->state == astia::tcp::connection_state::established);

    length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_una,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip, 0);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(child->peer_window == 0);

    u8 payload[10]{};

    for (usz index = 0; index < sizeof payload; ++index) {
        payload[index] = static_cast<u8>(index);
    }

    auto send_task = child->send(astia::span<const u8>(payload, sizeof payload));

    assert(!send_task.done());

    length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_una,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip, 100);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    while (!send_task.done()) {
        assert(send_task.resume());
    }

    assert(send_task.value() != nullptr);
    assert(*send_task.value() == 10);
    assert(ipv4.length == 20 + 10);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_retransmit_queue_and_backoff() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    u8  segment[128]{};
    usz length = build_syn_with_mss(segment, 40000, 80, 100, 4, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    auto* child = protocol.child_for_test(*listener);

    assert(child != nullptr);

    length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_nxt,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(child->state == astia::tcp::connection_state::established);

    const u32 first_seq = child->snd_nxt;
    const u8  payload[] = {'0', '1', '2', '3', '4', '5', '6', '7'};

    assert(protocol.try_send(*child, astia::span<const u8>(payload, sizeof payload)) ==
           8);
    assert(ipv4.sends == 3);

    astia::test::timer_advance(1000);

    assert(ipv4.sends == 4);
    assert(static_cast<u32>(last_header(ipv4).sequence) == first_seq);

    astia::test::timer_advance(1500);

    assert(ipv4.sends == 4);

    astia::test::timer_advance(500);

    assert(ipv4.sends == 5);
    assert(static_cast<u32>(last_header(ipv4).sequence) == first_seq);

    length = build_segment(segment, 40000, 80, child->rcv_nxt, first_seq + 4,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    // The retransmission doubled RTO to 4 s; without a fresh RTT sample
    // (Karn) the remaining segment waits out the backed-off value.
    astia::test::timer_advance(3999);

    assert(ipv4.sends == 5);

    astia::test::timer_advance(1);

    assert(ipv4.sends == 6);
    assert(static_cast<u32>(last_header(ipv4).sequence) == first_seq + 4);

    length = build_segment(segment, 40000, 80, child->rcv_nxt, first_seq + 8,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    astia::test::timer_advance(5000);

    assert(ipv4.sends == 6);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_listener_backlog_and_accept_once() {
    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80), 1);

    assert(listener != nullptr);

    u8  segment[128]{};
    usz length = build_segment(segment, 40000, 80, 100, 0, astia::tcp::flag_syn, nullptr,
                               0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    // A half-open child is kept, but never handed out.
    auto* first = protocol.child_for_test(*listener);

    assert(first != nullptr);
    assert(first->state == astia::tcp::connection_state::syn_received);
    assert(protocol.accept(*listener) == nullptr);

    length = build_segment(segment, 40000, 80, 101, first->snd_nxt, astia::tcp::flag_ack,
                           nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    // An established child is handed out once; the listener does not
    // re-deliver it.
    assert(protocol.accept(*listener) == first);
    assert(protocol.accept(*listener) == nullptr);

    length = build_segment(segment, 40001, 80, 200, 0, astia::tcp::flag_syn, nullptr, 0,
                           remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    auto* second = protocol.child_for_test(*listener);

    assert(second != nullptr);
    assert(second != first);

    const u32 sends = ipv4.sends;

    length = build_segment(segment, 40002, 80, 300, 0, astia::tcp::flag_syn, nullptr, 0,
                           remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    // A full backlog answers statelessly with a SYN cookie instead of
    // dropping the SYN; no TCB exists until the final ACK.
    assert(ipv4.sends == sends + 1);
    assert((last_header(ipv4).flags() & astia::tcp::flag_syn) != 0);
    assert((last_header(ipv4).flags() & astia::tcp::flag_ack) != 0);
    assert(static_cast<u32>(last_header(ipv4).acknowledgement) == 301);
    assert(protocol.connection_count() == 3); // listener + two children

    const u32 cookie_sequence = static_cast<u32>(last_header(ipv4).sequence);

    length = build_segment(segment, 40002, 80, 301, cookie_sequence + 1,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    // The cookie validates and materialises the child without a half-open
    // TCB ever existing.
    assert(protocol.connection_count() == 4);

    auto* cooked = protocol.accept(*listener);

    assert(cooked != nullptr);
    assert(cooked != first);
    assert(cooked != second);
    assert(cooked->state == astia::tcp::connection_state::established);
    assert(cooked->snd_una == cookie_sequence + 1);
    assert(protocol.accept(*listener) == nullptr);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_rtt_estimation() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto* child = establish(protocol, link, *listener);

    const u32 first = child->snd_nxt;
    u8        payload[100]{};

    assert(protocol.try_send(*child, astia::span<const u8>(payload, sizeof payload)) ==
           100);

    astia::test::timer_advance(500);

    u8  segment[128]{};
    usz length = build_segment(segment, 40000, 80, child->rcv_nxt, first + 100,
                               astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(child->rtt_valid);
    assert(child->srtt_ticks == 500);
    assert(child->rttvar_ticks == 250);
    assert(child->rto_ticks == 1500);

    const u32 second = child->snd_nxt;

    assert(protocol.try_send(*child, astia::span<const u8>(payload, sizeof payload)) ==
           100);

    const u32 sends = ipv4.sends;

    astia::test::timer_advance(1499);

    assert(ipv4.sends == sends);

    astia::test::timer_advance(1);

    assert(ipv4.sends == sends + 1);
    assert(static_cast<u32>(last_header(ipv4).sequence) == second);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_slow_start_and_congestion_avoidance() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto* child = establish(protocol, link, *listener);

    assert(child->cwnd == 4 * 536);

    const u32 first = child->snd_nxt;
    u8        payload[3000]{};

    const u32 sends = ipv4.sends;

    // Slow start allows the initial window (4*SMSS) and no more.
    assert(protocol.try_send(*child, astia::span<const u8>(payload, sizeof payload)) ==
           2144);
    assert(ipv4.sends == sends + 4);

    u8  segment[128]{};
    usz length = build_segment(segment, 40000, 80, child->rcv_nxt, first + 2144,
                               astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(child->cwnd == 2144 + 536);

    // Once cwnd reaches ssthresh, growth is one SMSS per RTT, not per ACK.
    child->ssthresh = child->cwnd;

    const u32 before = child->cwnd;
    const u32 next   = child->snd_nxt;

    assert(protocol.try_send(*child, astia::span<const u8>(payload, 536)) == 536);

    length = build_segment(segment, 40000, 80, child->rcv_nxt, next + 536,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(child->cwnd > before);
    assert(child->cwnd < before + 536);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_fast_retransmit() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto* child = establish(protocol, link, *listener);

    const u32 first = child->snd_nxt;

    u8 payload[3 * 536]{};

    const u32 sends = ipv4.sends;

    assert(protocol.try_send(*child, astia::span<const u8>(payload, sizeof payload)) ==
           3 * 536);
    assert(ipv4.sends == sends + 3);

    u8  segment[128]{};
    usz length = build_segment(segment, 40000, 80, child->rcv_nxt, first + 536,
                               astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(child->snd_una == first + 536);

    const u32 dup_sends = ipv4.sends;

    for (u32 index = 0; index < 3; ++index) {
        length = build_segment(segment, 40000, 80, child->rcv_nxt, first + 536,
                               astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

        receive(protocol, link, segment, length, remote_ip, local_ip);
    }

    // Three duplicate ACKs trigger one retransmission of the missing segment.
    assert(ipv4.sends == dup_sends + 1);
    assert(static_cast<u32>(last_header(ipv4).sequence) == first + 536);
    assert(child->ssthresh == 2 * 536);
    assert(child->cwnd == child->ssthresh + 3 * 536);
    assert(child->in_recovery);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_retransmit_all_inflight() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto* child = establish(protocol, link, *listener);

    // Open the send window beyond one initial burst so eight segments are in
    // flight; every one of them must be retransmittable.
    child->peer_window = 8000;
    child->cwnd        = 8 * 536;

    const u32 first = child->snd_nxt;

    u8 payload[8 * 536]{};

    const u32 sends = ipv4.sends;

    assert(protocol.try_send(*child, astia::span<const u8>(payload, sizeof payload)) ==
           8 * 536);
    assert(ipv4.sends == sends + 8);

    u32 tracked = 0;

    for (const astia::tcp::connection::unacked_segment& segment : child->unacked) {
        if (segment.used)
            ++tracked;
    }

    assert(tracked == 8);

    u8  segment[128]{};
    usz length = build_segment(segment, 40000, 80, child->rcv_nxt, first + 7 * 536,
                               astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    const u32 resend = ipv4.sends;

    astia::test::timer_advance(child->rto_ticks);

    assert(ipv4.sends == resend + 1);
    assert(static_cast<u32>(last_header(ipv4).sequence) == first + 7 * 536);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_send_limited_by_retransmit_slots() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto* child = establish(protocol, link, *listener);

    child->peer_window = 20000;
    child->cwnd        = 20 * 536;

    u8 payload[20 * 536]{};

    const u32 sends = ipv4.sends;

    // Only unacked_limit segments can be tracked, so try_send stops there
    // instead of emitting data it could never retransmit.
    assert(protocol.try_send(*child, astia::span<const u8>(payload, sizeof payload)) ==
           astia::tcp::connection::unacked_limit * 536);
    assert(ipv4.sends == sends + astia::tcp::connection::unacked_limit);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_window_update_on_read() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto* child = establish(protocol, link, *listener);

    constexpr u32 capacity = astia::tcp::connection::rx_capacity;

    u8 payload[1400]{};

    for (u32 offset = 0; offset < capacity;) {
        const u32 chunk = capacity - offset < sizeof payload
                              ? capacity - offset
                              : static_cast<u32>(sizeof payload);

        u8  segment[2048]{};
        usz length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_una,
                                   astia::tcp::flag_psh | astia::tcp::flag_ack, payload,
                                   chunk, remote_ip, local_ip);

        receive(protocol, link, segment, length, remote_ip, local_ip);

        offset += chunk;
    }

    assert(child->rx_count == capacity);
    assert(last_header(ipv4).window == 0);

    u8 output[2000]{};

    const u32 sends = ipv4.sends;

    assert(protocol.try_receive(*child, astia::span<u8>(output, 1000)) == 1000);

    // A significant drain advertises the reopened window immediately.
    assert(ipv4.sends == sends + 1);
    assert(last_header(ipv4).window == 1000);
    assert(static_cast<u32>(last_header(ipv4).acknowledgement) == child->rcv_nxt);

    // Small reads are coalesced.
    assert(protocol.try_receive(*child, astia::span<u8>(output, 100)) == 100);
    assert(ipv4.sends == sends + 1);

    assert(protocol.try_receive(*child, astia::span<u8>(output, 500)) == 500);
    assert(ipv4.sends == sends + 2);
    assert(last_header(ipv4).window == 1600);

    // With the window already advertised, an empty probe adds no traffic.
    u8  segment[64]{};
    usz length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_una,
                               astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(ipv4.sends == sends + 2);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_connection_pin_prevents_reuse() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    auto* first =
        protocol.connect(endpoint_of(local_ip, 40000), endpoint_of(remote_ip, 80), path);

    assert(first != nullptr);

    protocol.retain(*first);
    protocol.abort(*first);

    auto* second =
        protocol.connect(endpoint_of(local_ip, 40001), endpoint_of(remote_ip, 80), path);

    assert(second != nullptr);
    assert(second != first);

    protocol.release(*first);

    auto* third =
        protocol.connect(endpoint_of(local_ip, 40002), endpoint_of(remote_ip, 80), path);

    assert(third == first);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_simultaneous_close_enters_closing() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    auto* value =
        protocol.connect(endpoint_of(local_ip, 40000), endpoint_of(remote_ip, 80), path);

    assert(value != nullptr);

    u8  segment[128]{};
    usz length = build_segment(segment, 80, 40000, 500, value->snd_nxt,
                               astia::tcp::flag_syn | astia::tcp::flag_ack, nullptr, 0,
                               remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->state == astia::tcp::connection_state::established);

    protocol.close(*value);

    assert(value->state == astia::tcp::connection_state::fin_wait_1);

    // The peer's FIN arrives before it acknowledges ours.
    length = build_segment(segment, 80, 40000, value->rcv_nxt, 0, astia::tcp::flag_fin,
                           nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->state == astia::tcp::connection_state::closing);

    length = build_segment(segment, 80, 40000, value->rcv_nxt, value->snd_nxt,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->state == astia::tcp::connection_state::time_wait);

    astia::test::timer_advance(astia::tcp::connection::time_wait_ticks);

    assert(!value->used);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_randomised_isn() {
    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    auto* first =
        protocol.connect(endpoint_of(local_ip, 40000), endpoint_of(remote_ip, 80), path);
    auto* second =
        protocol.connect(endpoint_of(local_ip, 40001), endpoint_of(remote_ip, 80), path);

    assert(first != nullptr);
    assert(second != nullptr);
    assert(first->snd_una != second->snd_una);
    assert(first->snd_una != 0 && second->snd_una != 0);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_time_wait_eviction() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    astia::tcp::connection* connections[astia::tcp::tcp_protocol::max_connections]{};

    for (u32 index = 0; index < astia::tcp::tcp_protocol::max_connections; ++index) {
        connections[index] = protocol.connect(endpoint_of(local_ip, 40000 + index),
                                              endpoint_of(remote_ip, 80), path);

        assert(connections[index] != nullptr);
    }

    assert(protocol.connection_count() == astia::tcp::tcp_protocol::max_connections);

    for (astia::tcp::connection* value : connections) {
        value->state = astia::tcp::connection_state::time_wait;
    }

    // A socket still holding the first TCB protects it from reclamation.
    protocol.retain(*connections[0]);

    auto* extra =
        protocol.connect(endpoint_of(local_ip, 50000), endpoint_of(remote_ip, 80), path);

    assert(extra != nullptr);
    assert(extra != connections[0]);
    assert(connections[0]->used);
    assert(connections[0]->state == astia::tcp::connection_state::time_wait);
    assert(protocol.connection_count() == astia::tcp::tcp_protocol::max_connections);

    protocol.release(*connections[0]);

    for (astia::tcp::connection* value : connections) {
        if (value->used)
            protocol.abort(*value);
    }

    if (extra->used)
        protocol.abort(*extra);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_zero_window_persist_probe() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto* child = establish(protocol, link, *listener);

    u8  segment[128]{};
    usz length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_una,
                               astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip, 0);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(child->peer_window == 0);

    u8 payload[10]{};

    assert(protocol.try_send(*child, astia::span<const u8>(payload, sizeof payload)) ==
           0);
    assert(child->persisting);

    const u32 sends = ipv4.sends;

    astia::test::timer_advance(astia::tcp::connection::initial_persist_ticks);

    assert(ipv4.sends == sends + 1);
    assert((last_header(ipv4).flags() & astia::tcp::flag_ack) != 0);
    assert(static_cast<u32>(last_header(ipv4).sequence) == child->snd_nxt - 1);
    assert(ipv4.length == sizeof(astia::tcp::tcp_header));
    assert(child->persist_ticks == 2 * astia::tcp::connection::initial_persist_ticks);

    astia::test::timer_advance(child->persist_ticks - 1);

    assert(ipv4.sends == sends + 1);

    astia::test::timer_advance(1);

    assert(ipv4.sends == sends + 2);

    // The peer reopens its window; the persist timer stops and data flows.
    length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_una,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip, 100);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(!child->persisting);

    const u32 resumed = ipv4.sends;

    assert(protocol.try_send(*child, astia::span<const u8>(payload, sizeof payload)) ==
           10);
    assert(ipv4.sends == resumed + 1);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_timestamp_negotiation_and_rtt() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    auto* value =
        protocol.connect(endpoint_of(local_ip, 40000), endpoint_of(remote_ip, 80), path);

    assert(value != nullptr);

    const test_options syn = read_options(ipv4.segment, ipv4.length);

    assert(syn.mss == astia::tcp::tcp_protocol::mss);
    assert(syn.sack);
    assert(syn.timestamp);

    test_options reply{};

    reply.mss       = 536;
    reply.sack      = true;
    reply.timestamp = true;
    reply.tsval     = 1000;
    reply.tsecr     = syn.tsval;

    u8  segment[256]{};
    usz length = build_segment_with_options(segment, 80, 40000, 500, value->snd_nxt,
                                            astia::tcp::flag_syn | astia::tcp::flag_ack,
                                            nullptr, 0, remote_ip, local_ip, 4096, reply);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->ts_enabled);
    assert(value->sack_ok);
    assert(value->ts_recent == 1000);

    astia::test::timer_advance(10);

    u8 payload[100]{};

    assert(protocol.try_send(*value, astia::span<const u8>(payload, sizeof payload)) ==
           100);

    const test_options data = read_options(ipv4.segment, ipv4.length);

    assert(data.timestamp);
    assert(data.tsecr == 1000);

    astia::test::timer_advance(500);

    test_options ack{};

    ack.timestamp = true;
    ack.tsval     = 3000;
    ack.tsecr     = data.tsval;

    length = build_segment_with_options(segment, 80, 40000, value->rcv_nxt,
                                        value->snd_nxt, astia::tcp::flag_ack, nullptr, 0,
                                        remote_ip, local_ip, 4096, ack);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->rtt_valid);
    assert(value->srtt_ticks == 500);
    assert(value->ts_recent == 3000);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_sack_receiver_reports_blocks() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    test_options syn{};

    syn.mss       = 536;
    syn.sack      = true;
    syn.timestamp = true;
    syn.tsval     = 100;

    u8  segment[256]{};
    usz length =
        build_segment_with_options(segment, 40000, 80, 100, 0, astia::tcp::flag_syn,
                                   nullptr, 0, remote_ip, local_ip, 4096, syn);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    auto* child = protocol.child_for_test(*listener);

    assert(child != nullptr);
    assert(child->sack_ok);
    assert(child->ts_enabled);

    const test_options synack = read_options(ipv4.segment, ipv4.length);

    assert(synack.mss == astia::tcp::tcp_protocol::mss);
    assert(synack.sack);
    assert(synack.timestamp);

    test_options ack{};

    ack.timestamp = true;
    ack.tsval     = 200;
    ack.tsecr     = synack.tsval;

    length = build_segment_with_options(segment, 40000, 80, child->rcv_nxt,
                                        child->snd_nxt, astia::tcp::flag_ack, nullptr, 0,
                                        remote_ip, local_ip, 4096, ack);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(child->state == astia::tcp::connection_state::established);

    const u32 base = child->rcv_nxt;

    test_options out_of_order{};

    out_of_order.timestamp = true;
    out_of_order.tsval     = 300;
    out_of_order.tsecr     = synack.tsval;

    length =
        build_segment_with_options(segment, 40000, 80, base + 5, child->snd_una,
                                   astia::tcp::flag_psh | astia::tcp::flag_ack, "world",
                                   5, remote_ip, local_ip, 4096, out_of_order);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    const test_options reply = read_options(ipv4.segment, ipv4.length);

    assert(reply.timestamp);
    assert(reply.block_count == 1);
    assert(reply.blocks[0].left == base + 5);
    assert(reply.blocks[0].right == base + 10);
    assert(child->buffered() == 0);

    test_options fill = out_of_order;

    fill.tsval = 301;

    length = build_segment_with_options(segment, 40000, 80, base, child->snd_una,
                                        astia::tcp::flag_psh | astia::tcp::flag_ack,
                                        "hello", 5, remote_ip, local_ip, 4096, fill);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    astia::test::timer_advance(astia::tcp::connection::delayed_ack_ticks);

    const test_options filled = read_options(ipv4.segment, ipv4.length);

    assert(filled.block_count == 0);
    assert(child->buffered() == 10);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_sack_sender_marks_blocks() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    auto* value =
        protocol.connect(endpoint_of(local_ip, 40000), endpoint_of(remote_ip, 80), path);

    assert(value != nullptr);

    test_options reply{};

    reply.mss  = 536;
    reply.sack = true;

    u8  segment[256]{};
    usz length = build_segment_with_options(segment, 80, 40000, 500, value->snd_nxt,
                                            astia::tcp::flag_syn | astia::tcp::flag_ack,
                                            nullptr, 0, remote_ip, local_ip, 4096, reply);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->sack_ok);
    assert(!value->ts_enabled);

    value->peer_window = 8000;
    value->cwnd        = 5 * 536;

    const u32 first = value->snd_nxt;

    u8 payload[5 * 536]{};

    assert(protocol.try_send(*value, astia::span<const u8>(payload, sizeof payload)) ==
           5 * 536);

    test_options sack{};

    sack.block_count     = 1;
    sack.blocks[0].left  = first + 536;
    sack.blocks[0].right = first + 5 * 536;

    length = build_segment_with_options(segment, 80, 40000, value->rcv_nxt, first,
                                        astia::tcp::flag_ack, nullptr, 0, remote_ip,
                                        local_ip, 4096, sack);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    u32 sacked = 0;

    for (const astia::tcp::connection::unacked_segment& entry : value->unacked) {
        if (!entry.used)
            continue;

        if (entry.sacked)
            ++sacked;

        if (entry.seq == first)
            assert(!entry.sacked);
    }

    assert(sacked == 4);

    const u32 sends = ipv4.sends;

    astia::test::timer_advance(value->rto_ticks);

    // A timeout clears SACK state and always retransmits the left edge.
    assert(ipv4.sends == sends + 1);
    assert(static_cast<u32>(last_header(ipv4).sequence) == first);

    for (const astia::tcp::connection::unacked_segment& entry : value->unacked) {
        assert(!entry.sacked);
    }

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_window_scaling_negotiation() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    auto* value =
        protocol.connect(endpoint_of(local_ip, 40000), endpoint_of(remote_ip, 80), path);

    assert(value != nullptr);

    const test_options syn = read_options(ipv4.segment, ipv4.length);

    assert(syn.window_scale);
    assert(syn.ws_shift == astia::tcp::connection::window_shift);

    test_options reply{};

    reply.mss          = 536;
    reply.sack         = true;
    reply.window_scale = true;
    reply.ws_shift     = 2;

    u8  segment[2048]{};
    usz length = build_segment_with_options(segment, 80, 40000, 500, value->snd_nxt,
                                            astia::tcp::flag_syn | astia::tcp::flag_ack,
                                            nullptr, 0, remote_ip, local_ip, 4096, reply);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->ws_enabled);
    assert(value->snd_wscale == 2);

    test_options ack{};

    length = build_segment_with_options(segment, 80, 40000, value->rcv_nxt,
                                        value->snd_nxt, astia::tcp::flag_ack, nullptr, 0,
                                        remote_ip, local_ip, 1000, ack);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->peer_window == 4000);

    u8 data[1000]{};

    length = build_segment(segment, 80, 40000, value->rcv_nxt, value->snd_una,
                           astia::tcp::flag_psh | astia::tcp::flag_ack, data, sizeof data,
                           remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    astia::test::timer_advance(astia::tcp::connection::delayed_ack_ticks);

    assert(last_header(ipv4).window == (astia::tcp::connection::rx_capacity - 1000) >>
                                           astia::tcp::connection::window_shift);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_sack_recovery_retransmits_next_hole() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    auto* value =
        protocol.connect(endpoint_of(local_ip, 40000), endpoint_of(remote_ip, 80), path);

    assert(value != nullptr);

    test_options reply{};

    reply.mss  = 536;
    reply.sack = true;

    u8  segment[256]{};
    usz length = build_segment_with_options(segment, 80, 40000, 500, value->snd_nxt,
                                            astia::tcp::flag_syn | astia::tcp::flag_ack,
                                            nullptr, 0, remote_ip, local_ip, 4096, reply);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->sack_ok);

    value->peer_window = 8000;
    value->cwnd        = 5 * 536;

    const u32 first = value->snd_nxt;

    u8 payload[5 * 536]{};

    assert(protocol.try_send(*value, astia::span<const u8>(payload, sizeof payload)) ==
           5 * 536);

    test_options sack{};

    sack.block_count     = 1;
    sack.blocks[0].left  = first + 3 * 536;
    sack.blocks[0].right = first + 5 * 536;

    const u32 acked = first + 536;

    length = build_segment_with_options(segment, 80, 40000, value->rcv_nxt, acked,
                                        astia::tcp::flag_ack, nullptr, 0, remote_ip,
                                        local_ip, 4096, sack);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    for (u32 index = 0; index < 3; ++index) {
        length = build_segment_with_options(segment, 80, 40000, value->rcv_nxt, acked,
                                            astia::tcp::flag_ack, nullptr, 0, remote_ip,
                                            local_ip, 4096, sack);

        receive(protocol, link, segment, length, remote_ip, local_ip);
    }

    // Fast retransmit repairs the left edge.
    assert(value->in_recovery);
    assert(static_cast<u32>(last_header(ipv4).sequence) == first + 536);

    // A partial ACK advances past that hole; SACK says segments four and
    // five arrived, so the next repair must be segment three.
    length = build_segment_with_options(segment, 80, 40000, value->rcv_nxt,
                                        first + 2 * 536, astia::tcp::flag_ack, nullptr, 0,
                                        remote_ip, local_ip, 4096, sack);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(static_cast<u32>(last_header(ipv4).sequence) == first + 2 * 536);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_keepalive_probes_and_timeout() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto* child = establish(protocol, link, *listener);

    protocol.configure_keepalive(*child, true, 1000, 1000, 2);

    assert(child->keepalive_armed);

    const u32 sends = ipv4.sends;

    astia::test::timer_advance(1000);

    assert(ipv4.sends == sends + 1);
    assert((last_header(ipv4).flags() & astia::tcp::flag_ack) != 0);
    assert(static_cast<u32>(last_header(ipv4).sequence) == child->snd_nxt - 1);
    assert(child->keepalive_probes == 1);

    astia::test::timer_advance(1000);

    assert(ipv4.sends == sends + 2);
    assert(child->keepalive_probes == 2);

    // The third unanswered probe exceeds the configured count.
    astia::test::timer_advance(1000);

    assert(ipv4.sends == sends + 2);
    assert(!child->used);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_keepalive_reply_resets_idle() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto* child = establish(protocol, link, *listener);

    protocol.configure_keepalive(*child, true, 1000, 1000, 2);

    astia::test::timer_advance(1000);

    assert(child->keepalive_probes == 1);

    u8  segment[64]{};
    usz length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_una,
                               astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(child->keepalive_probes == 0);

    const u32 sends = ipv4.sends;

    astia::test::timer_advance(999);

    assert(ipv4.sends == sends);

    astia::test::timer_advance(1);

    assert(ipv4.sends == sends + 1);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_path_mtu_shrinks_and_splits() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto* child = establish(protocol, link, *listener);

    child->peer_window = 8000;
    child->cwnd        = 4 * 536;

    const u32 first = child->snd_nxt;
    u8        payload[1000]{};

    assert(protocol.try_send(*child, astia::span<const u8>(payload, sizeof payload)) ==
           1000);

    astia::net::path_mtu(astia::net::protocol_id::tcp, address_of(local_ip),
                         address_of(remote_ip), 300);

    assert(child->peer_mss == 248);
    assert(child->max_mss == 248);

    const u32 sends = ipv4.sends;

    astia::test::timer_advance(child->rto_ticks);

    assert(ipv4.sends == sends + 1);
    assert(static_cast<u32>(last_header(ipv4).sequence) == first);
    assert(ipv4.length == sizeof(astia::tcp::tcp_header) + 248);

    astia::test::timer_advance(child->rto_ticks);

    assert(static_cast<u32>(last_header(ipv4).sequence) == first + 248);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_failed_transmit_is_not_counted() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto* child = establish(protocol, link, *listener);

    const u32 before = child->snd_nxt;

    u8 payload[100]{};

    astia::tcp::test_hooks::fail_next_transmit();

    const i64 sent =
        protocol.try_send(*child, astia::span<const u8>(payload, sizeof payload));

    assert(sent < 0);
    assert(child->snd_nxt == before);

    for (const astia::tcp::connection::unacked_segment& segment : child->unacked) {
        assert(!segment.used);
    }

    const i64 retried =
        protocol.try_send(*child, astia::span<const u8>(payload, sizeof payload));

    assert(retried == 100);
    assert(child->snd_nxt == before + 100);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_concurrent_send_serialises() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    sink_ipv4                ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto* child = establish(protocol, link, *listener);

    child->peer_window = 8192;
    child->cwnd        = 8192;

    const u32 before = child->snd_nxt;

    constexpr u32 threads = 4;
    constexpr u32 amount  = 100;

    std::barrier     start(threads);
    std::atomic<i64> total{0};

    auto worker = [&] {
        u8 payload[amount]{};

        start.arrive_and_wait();

        total += protocol.try_send(*child, astia::span<const u8>(payload, amount));
    };

    std::thread first(worker);
    std::thread second(worker);
    std::thread third(worker);
    std::thread stop(worker);

    // Concurrent RX/ACK processing contends for the same state lock.
    std::thread receiver([&] {
        u8  segment[64]{};
        usz length = build_segment(segment, 40000, 80, child->rcv_nxt, 0,
                                   astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

        for (u32 index = 0; index < 500; ++index) {
            receive(protocol, link, segment, length, remote_ip, local_ip);
        }
    });

    first.join();
    second.join();
    third.join();
    stop.join();
    receiver.join();

    assert(total == threads * amount);
    assert(child->snd_nxt == before + threads * amount);

    u32 used = 0;

    for (const astia::tcp::connection::unacked_segment& segment : child->unacked) {
        if (segment.used)
            ++used;
    }

    assert(used == threads);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_sack_receiver_reports_many_blocks() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    test_options syn{};

    syn.mss  = 536;
    syn.sack = true;

    u8  segment[256]{};
    usz length =
        build_segment_with_options(segment, 40000, 80, 100, 0, astia::tcp::flag_syn,
                                   nullptr, 0, remote_ip, local_ip, 4096, syn);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    auto* child = protocol.child_for_test(*listener);

    assert(child != nullptr);
    assert(child->sack_ok);

    length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_nxt,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(child->state == astia::tcp::connection_state::established);

    const u32 base = child->rcv_nxt;

    for (u32 index = 0; index < astia::tcp::connection::pending_limit; ++index) {
        const u32 offset = 10 + index * 20;

        length = build_segment(segment, 40000, 80, base + offset, child->snd_una,
                               astia::tcp::flag_psh | astia::tcp::flag_ack, "abcde", 5,
                               remote_ip, local_ip);

        receive(protocol, link, segment, length, remote_ip, local_ip);
    }

    u32 pending = 0;

    for (const astia::tcp::connection::pending_segment& entry : child->pending) {
        if (entry.used)
            ++pending;
    }

    assert(pending == astia::tcp::connection::pending_limit);

    const test_options reply = read_options(ipv4.segment, ipv4.length);

    assert(reply.block_count == 4);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_sack_partial_block_does_not_mark() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    auto* value =
        protocol.connect(endpoint_of(local_ip, 40000), endpoint_of(remote_ip, 80), path);

    assert(value != nullptr);

    test_options reply{};

    reply.mss  = 536;
    reply.sack = true;

    u8  segment[256]{};
    usz length = build_segment_with_options(segment, 80, 40000, 500, value->snd_nxt,
                                            astia::tcp::flag_syn | astia::tcp::flag_ack,
                                            nullptr, 0, remote_ip, local_ip, 4096, reply);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    value->peer_window = 8000;
    value->cwnd        = 536;

    const u32 first = value->snd_nxt;
    u8        payload[536]{};

    assert(protocol.try_send(*value, astia::span<const u8>(payload, sizeof payload)) ==
           536);

    test_options sack{};

    sack.block_count     = 1;
    sack.blocks[0].left  = first;
    sack.blocks[0].right = first + 268;

    length = build_segment_with_options(segment, 80, 40000, value->rcv_nxt, first,
                                        astia::tcp::flag_ack, nullptr, 0, remote_ip,
                                        local_ip, 4096, sack);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(!value->unacked[0].sacked);
    assert(value->sacked_bytes == 0);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_sack_pipe_allows_new_data() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    auto* value =
        protocol.connect(endpoint_of(local_ip, 40000), endpoint_of(remote_ip, 80), path);

    assert(value != nullptr);

    test_options reply{};

    reply.mss  = 536;
    reply.sack = true;

    u8  segment[256]{};
    usz length = build_segment_with_options(segment, 80, 40000, 500, value->snd_nxt,
                                            astia::tcp::flag_syn | astia::tcp::flag_ack,
                                            nullptr, 0, remote_ip, local_ip, 4096, reply);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    value->peer_window = 8000;
    value->cwnd        = 4 * 536;

    const u32 first = value->snd_nxt;

    u8 payload[4 * 536]{};

    assert(protocol.try_send(*value, astia::span<const u8>(payload, sizeof payload)) ==
           4 * 536);

    test_options sack{};

    sack.block_count     = 1;
    sack.blocks[0].left  = first + 536;
    sack.blocks[0].right = first + 4 * 536;

    length = build_segment_with_options(segment, 80, 40000, value->rcv_nxt, first,
                                        astia::tcp::flag_ack, nullptr, 0, remote_ip,
                                        local_ip, 4096, sack);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->sacked_bytes == 3 * 536);

    // Three SACKed segments left the network but still occupy the window;
    // the cwnd pipe estimate must allow three replacements.
    assert(protocol.try_send(*value, astia::span<const u8>(payload, 3 * 536)) == 3 * 536);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_mtu_black_hole_collapses() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    u8  segment[256]{};
    usz length = build_syn_with_mss(segment, 40000, 80, 100, 1200, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    auto* child = protocol.child_for_test(*listener);

    assert(child != nullptr);
    assert(child->peer_mss == 1200);
    assert(child->max_mss == 1200);

    length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_nxt,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    child->peer_window = 8000;
    child->cwnd        = 4 * 1200;

    u8 payload[1200]{};

    assert(protocol.try_send(*child, astia::span<const u8>(payload, sizeof payload)) ==
           1200);

    astia::test::timer_advance(child->rto_ticks);

    assert(child->peer_mss == 1200);

    astia::test::timer_advance(child->rto_ticks);

    // A second timeout at the same size halves the path MSS and the split
    // retransmission fits it.
    assert(child->peer_mss == 600);
    assert(ipv4.length == sizeof(astia::tcp::tcp_header) + 600);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_mtu_recovers_upward() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    u8  segment[256]{};
    usz length = build_syn_with_mss(segment, 40000, 80, 100, 1200, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    auto* child = protocol.child_for_test(*listener);

    assert(child != nullptr);

    length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_nxt,
                           astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    child->peer_mss      = 500;
    child->max_mss       = 1200;
    child->mtu_successes = 0;

    u8 payload[100]{};

    for (u32 index = 0; index < astia::tcp::connection::mss_probe_acks; ++index) {
        assert(protocol.try_send(*child,
                                 astia::span<const u8>(payload, sizeof payload)) == 100);

        length = build_segment(segment, 40000, 80, child->rcv_nxt, child->snd_nxt,
                               astia::tcp::flag_ack, nullptr, 0, remote_ip, local_ip);

        receive(protocol, link, segment, length, remote_ip, local_ip);
    }

    assert(child->peer_mss == 600);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_syn_cookie_preserves_negotiation() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80), 1);

    assert(listener != nullptr);

    u8  segment[256]{};
    usz length = build_segment(segment, 40000, 80, 100, 0, astia::tcp::flag_syn, nullptr,
                               0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    test_options syn{};

    syn.mss          = 1200;
    syn.sack         = true;
    syn.timestamp    = true;
    syn.tsval        = 500;
    syn.window_scale = true;
    syn.ws_shift     = 2;

    length = build_segment_with_options(segment, 40001, 80, 200, 0, astia::tcp::flag_syn,
                                        nullptr, 0, remote_ip, local_ip, 4096, syn);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    const test_options synack = read_options(ipv4.segment, ipv4.length);

    assert(synack.timestamp);
    assert(synack.sack);
    assert(synack.window_scale);
    assert(synack.ws_shift == astia::tcp::connection::window_shift);

    const u32 cookie = static_cast<u32>(last_header(ipv4).sequence);

    test_options ack{};

    ack.timestamp = true;
    ack.tsval     = 600;
    ack.tsecr     = synack.tsval;

    length = build_segment_with_options(segment, 40001, 80, 201, cookie + 1,
                                        astia::tcp::flag_ack, nullptr, 0, remote_ip,
                                        local_ip, 1000, ack);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    auto* filler = protocol.child_for_test(*listener);

    assert(filler != nullptr);
    assert(filler->state == astia::tcp::connection_state::syn_received);

    auto* child = protocol.accept(*listener);

    assert(child != nullptr);
    assert(child->state == astia::tcp::connection_state::established);
    assert(child->ts_enabled);
    assert(child->sack_ok);
    assert(child->ws_enabled);
    assert(child->snd_wscale == 2);
    assert(child->peer_window == 4000);

    // A tampered cookie must not materialise a TCB.
    const u32 count = protocol.connection_count();
    const u32 sends = ipv4.sends;

    length = build_segment_with_options(segment, 40002, 80, 301, cookie + 2,
                                        astia::tcp::flag_ack, nullptr, 0, remote_ip,
                                        local_ip, 1000, ack);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(protocol.connection_count() == count);
    assert(ipv4.sends == sends + 1);
    assert((last_header(ipv4).flags() & astia::tcp::flag_rst) != 0);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_ecn_negotiation_and_response() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    auto* value =
        protocol.connect(endpoint_of(local_ip, 40000), endpoint_of(remote_ip, 80), path);

    assert(value != nullptr);
    assert((last_header(ipv4).flags() & astia::tcp::flag_ece) != 0);
    assert((last_header(ipv4).flags() & astia::tcp::flag_cwr) != 0);

    test_options reply{};

    reply.mss = 536;

    u8  segment[256]{};
    usz length = build_segment_with_options(segment, 80, 40000, 500, value->snd_nxt,
                                            astia::tcp::flag_syn | astia::tcp::flag_ack |
                                                astia::tcp::flag_ece,
                                            nullptr, 0, remote_ip, local_ip, 4096, reply);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->ecn_enabled);

    u8 payload[100]{};

    assert(protocol.try_send(*value, astia::span<const u8>(payload, sizeof payload)) ==
           100);

    assert(ipv4.traffic_class == 1); // ECT(0)
    assert((last_header(ipv4).flags() & astia::tcp::flag_cwr) == 0);

    length = build_segment(segment, 80, 40000, value->rcv_nxt, value->snd_nxt,
                           astia::tcp::flag_ack | astia::tcp::flag_ece, nullptr, 0,
                           remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->ecn_ce_seen);
    assert(value->ecn_cwr);
    assert(value->cwnd == value->ssthresh);

    assert(protocol.try_send(*value, astia::span<const u8>(payload, sizeof payload)) ==
           100);

    assert((last_header(ipv4).flags() & astia::tcp::flag_cwr) != 0);
    assert(!value->ecn_cwr);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_delayed_ack_rules() {
    astia::test::timer_reset();

    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);

    auto* child = establish(protocol, link, *listener);

    u8  segment[128]{};
    u8  payload[100]{};
    u32 sends = ipv4.sends;

    deliver(protocol, link, *child, child->rcv_nxt, payload, sizeof payload);

    assert(child->delayed_ack);
    assert(ipv4.sends == sends);

    // The second segment releases the ACK immediately.
    deliver(protocol, link, *child, child->rcv_nxt, payload, sizeof payload);

    assert(!child->delayed_ack);
    assert(ipv4.sends == sends + 1);

    sends = ipv4.sends;

    // A lone segment waits for the timer.
    deliver(protocol, link, *child, child->rcv_nxt, payload, sizeof payload);

    assert(child->delayed_ack);
    assert(ipv4.sends == sends);

    astia::test::timer_advance(astia::tcp::connection::delayed_ack_ticks);

    assert(!child->delayed_ack);
    assert(ipv4.sends == sends + 1);

    sends = ipv4.sends;

    // Draining the ring flushes a pending ACK with the new window.
    deliver(protocol, link, *child, child->rcv_nxt, payload, sizeof payload);

    u8 output[100]{};

    assert(protocol.try_receive(*child, astia::span<u8>(output, sizeof output)) == 100);
    assert(ipv4.sends == sends + 1);
    assert(!child->delayed_ack);

    (void) segment;

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_link_teardown_aborts_connection() {
    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    astia::tcp::route path{};

    path.egress           = astia::net::link_ref::of(link);
    path.link_destination = astia::net::address::from_packet(peer_mac, 6);
    path.source           = address_of(local_ip);
    path.destination      = address_of(remote_ip);

    auto* value =
        protocol.connect(endpoint_of(local_ip, 40000), endpoint_of(remote_ip, 80), path);

    assert(value != nullptr);

    u8  segment[128]{};
    usz length = build_segment(segment, 80, 40000, 500, value->snd_nxt,
                               astia::tcp::flag_syn | astia::tcp::flag_ack, nullptr, 0,
                               remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    assert(value->state == astia::tcp::connection_state::established);

    const astia::net::link_ref handle = astia::net::link_ref::of(link);

    link.invalidate_identity();

    assert(astia::net::resolve_link(handle).get() == nullptr);

    protocol.link_down(handle);

    assert(value->state == astia::tcp::connection_state::closed);

    const u8 payload[] = "lost";

    assert(protocol.try_send(
               *value, astia::span<const u8>(payload, sizeof payload - 1)) == -ENOTCONN);

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

void test_stale_link_handle_does_not_dereference() {
    auto* transient = new capture_link;

    const astia::net::link_ref stale = astia::net::link_ref::of(*transient);

    assert(astia::net::resolve_link(stale).get() == transient);

    delete transient;

    assert(astia::net::resolve_link(stale).get() == nullptr);
}

void test_time_unit_conversions() {
    assert(astia::tcp::milliseconds_to_nanoseconds(0) == 0);
    assert(astia::tcp::milliseconds_to_nanoseconds(1) == 1'000'000);
    assert(astia::tcp::milliseconds_to_nanoseconds(1000) == 1'000'000'000);
    assert(astia::tcp::milliseconds_to_nanoseconds(60000) == 60'000'000'000ull);

    // The host timer runs at 1 kHz: one tick is one millisecond.
    assert(astia::tcp::ticks_to_milliseconds(0) == 0);
    assert(astia::tcp::ticks_to_milliseconds(1000) == 1000);
    assert(astia::tcp::ticks_to_milliseconds(2500) == 2500);

    // One epoch per minute at the same rate.
    assert(astia::tcp::cookie_epoch(0) == 0);
    assert(astia::tcp::cookie_epoch(59999) == 0);
    assert(astia::tcp::cookie_epoch(60000) == 1);
    assert(astia::tcp::cookie_epoch(119999) == 1);
    assert(astia::tcp::cookie_epoch(120000) == 2);
}

void test_listener_readiness_follows_the_accept_queue() {
    astia::tcp::tcp_protocol protocol;
    capture_ipv4             ipv4;
    capture_link             link;

    assert(astia::net::register_protocol(protocol));
    assert(astia::net::register_protocol(ipv4));

    auto* listener = protocol.listen(endpoint_of(local_ip, 80));

    assert(listener != nullptr);
    assert(!protocol.acceptable(*listener));

    u8  segment[128]{};
    usz length = build_segment(segment, 40000, 80, 100, 0, astia::tcp::flag_syn, nullptr,
                               0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    // A half-open child is not acceptable until the final ACK.
    assert(!protocol.acceptable(*listener));

    auto* child = protocol.child_for_test(*listener);

    assert(child != nullptr);

    length = build_segment(segment, 40000, 80, 101, child->snd_nxt, astia::tcp::flag_ack,
                           nullptr, 0, remote_ip, local_ip);

    receive(protocol, link, segment, length, remote_ip, local_ip);

    // The event latch is set, and the accept queue really holds a child.
    assert((listener->events & astia::tcp::tcp_protocol::event_child) != 0);
    assert(protocol.acceptable(*listener));

    assert(protocol.accept(*listener) == child);

    // accept() hands the child out without consuming the latch, so a
    // poll() driven by the latch would report readable forever.  Readiness
    // must follow the queue.
    assert((listener->events & astia::tcp::tcp_protocol::event_child) != 0);
    assert(!protocol.acceptable(*listener));

    astia::net::unregister_protocol(ipv4);
    astia::net::unregister_protocol(protocol);
}

int main() {
    test_flags_and_offset();
    test_syn_checksum();
    test_payload_checksum();
    test_passive_handshake_and_data();
    test_peek_and_readiness_notifier();
    test_active_handshake();
    test_bad_checksum_is_dropped();
    test_zero_checksum_is_dropped();
    test_valid_checksum_and_odd_payload_accepted();
    test_truncated_segment_is_dropped();
    test_connect_wait();
    test_accept_and_receive();
    test_receive_timeout();
    test_reset_sends_rst();
    test_retransmit_syn_and_data();
    test_active_close();
    test_reuse_address();
    test_out_of_order_reassembly();
    test_receive_queue_overflow();
    test_receive_queue_partial_window();
    test_receive_ring_concurrent();
    test_receive_wakeup_not_lost();
    test_reset_unknown_and_rst_abort();
    test_mss_negotiation();
    test_peer_window_blocks_send();
    test_retransmit_queue_and_backoff();
    test_listener_backlog_and_accept_once();
    test_listener_readiness_follows_the_accept_queue();
    test_rtt_estimation();
    test_slow_start_and_congestion_avoidance();
    test_fast_retransmit();
    test_retransmit_all_inflight();
    test_send_limited_by_retransmit_slots();
    test_window_update_on_read();
    test_connection_pin_prevents_reuse();
    test_simultaneous_close_enters_closing();
    test_randomised_isn();
    test_time_wait_eviction();
    test_zero_window_persist_probe();
    test_timestamp_negotiation_and_rtt();
    test_sack_receiver_reports_blocks();
    test_sack_sender_marks_blocks();
    test_window_scaling_negotiation();
    test_sack_recovery_retransmits_next_hole();
    test_keepalive_probes_and_timeout();
    test_keepalive_reply_resets_idle();
    test_path_mtu_shrinks_and_splits();
    test_failed_transmit_is_not_counted();
    test_concurrent_send_serialises();
    test_sack_receiver_reports_many_blocks();
    test_sack_partial_block_does_not_mark();
    test_sack_pipe_allows_new_data();
    test_mtu_black_hole_collapses();
    test_mtu_recovers_upward();
    test_syn_cookie_preserves_negotiation();
    test_ecn_negotiation_and_response();
    test_delayed_ack_rules();
    test_link_teardown_aborts_connection();
    test_stale_link_handle_does_not_dereference();
    test_time_unit_conversions();

    return 0;
}
