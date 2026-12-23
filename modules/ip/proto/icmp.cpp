#include "icmp.hpp"

#include <astia/atomic.hpp>
#include <astia/net/builder.hpp>
#include <astia/net/checksum.hpp>

#include "../headers/icmp.hpp"
#include "../headers/ipv4.hpp"
#include "mapping.hpp"

namespace astia::ip {
    namespace {
        constexpr u32 max_datagram = net::datagram_capacity;
        constexpr u32 max_payload  = max_datagram - sizeof(ipv4_header);

        u8   reply_buffer[max_datagram]{};
        bool reply_busy = false;

        /// Byte copy for packet buffers, which are not aligned for the header
        /// types (astiakrn#1322): never cast them to a struct pointer.
        void copy_bytes(u8* destination, const void* source, usz count) {
            const auto* from = static_cast<const u8*>(source);

            for (usz index = 0; index < count; ++index) {
                destination[index] = from[index];
            }
        }
    } // namespace

    void send_icmp_error(net::link& egress, const net::address& link_destination,
                         const ipv4_header&      original,
                         const net::packet_view& original_payload, icmp_type type,
                         u8 code, u32 parameter) {
        if (!link_destination.valid())
            return;

        const auto unusable = [](const ipv4_address& value) {
            const u8* bytes = value.bytes();

            // Unspecified, multicast and limited broadcast sources cannot
            // receive an answer.
            if (bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 0 && bytes[3] == 0)
                return true;

            if ((bytes[0] & 0xf0) == 0xe0)
                return true;

            return bytes[0] == 0xff && bytes[1] == 0xff && bytes[2] == 0xff &&
                   bytes[3] == 0xff;
        };

        if (unusable(original.source) || unusable(original.destination))
            return;

        // Never answer an ICMP error with another ICMP error (RFC 1122).
        if (original.protocol.get() == ip_protocol::icmp &&
            original_payload.length != 0) {
            u8 first = 0;

            if (original_payload.copy_to(&first, 1)) {
                if (first == 3 || first == 4 || first == 5 || first == 11 || first == 12)
                    return;
            }
        }

        u8 storage[sizeof(ipv4_header) + sizeof(icmp_header) + sizeof(ipv4_header) + 8]{};

        net::packet_builder builder(storage, sizeof storage);

        // Quote the IPv4 header and the first eight payload bytes, the
        // minimum an ICMP error carries.
        const usz quoted = original_payload.length < 8 ? original_payload.length : 8;

        u8* quote = builder.prepend(sizeof(ipv4_header) + quoted);

        if (quote == nullptr)
            return;

        for (usz index = 0; index < sizeof(ipv4_header); ++index) {
            quote[index] = reinterpret_cast<const u8*>(&original)[index];
        }

        (void) original_payload.slice(0, static_cast<u32>(quoted))
            .copy_to(quote + sizeof(ipv4_header), static_cast<u32>(quoted));

        u8* message = builder.prepend(sizeof(icmp_header));
        if (message == nullptr)
            return;

        icmp_header header{};

        header.type = type;
        header.code = code;
        header.rest = parameter;

        copy_bytes(message, &header, sizeof header);

        header.checksum_value =
            net::internet_checksum_value(message, static_cast<usz>(builder.length()));

        copy_bytes(message, &header, sizeof header);

        net::protocol_tx request{};

        request.egress           = net::link_ref::of(egress);
        request.link_destination = link_destination;
        request.source           = net::address::from_address(
            net::address_family::inet, original.destination.bytes(), ipv4_address::size);
        request.destination = net::address::from_address(
            net::address_family::inet, original.source.bytes(), ipv4_address::size);
        request.upper   = net::protocol_id::icmp;
        request.builder = &builder;

        // RX context cannot co_await; the Ethernet link completes
        // synchronously, so driving the chain once is enough.
        auto operation = net::tx(net::protocol_id::ipv4, request);

        if (operation.valid())
            operation.resume();
    }

    net::protocol_id icmp_protocol::id() const {
        return net::protocol_id::icmp;
    }

    usz build_echo_reply(const net::packet_view& request, span<u8> message) {
        if (request.length < sizeof(icmp_echo_header) || request.length > max_payload)
            return 0;

        if (message.size() < request.length)
            return 0;

        const icmp_echo_header icmp = request.slice<icmp_echo_header>();

        if (icmp.type.get() != icmp_type::echo_request || icmp.code != 0)
            return 0;

        if (net::internet_checksum_value(request, request.length) != 0)
            return 0;

        const usz body_length = request.length - sizeof icmp;

        if (!request.slice(static_cast<u32>(sizeof icmp), static_cast<u32>(body_length))
                 .copy_to(message.data() + sizeof icmp, body_length))
            return 0;

        icmp_echo_header out = icmp;

        out.type           = icmp_type::echo_reply;
        out.checksum_value = 0;

        copy_bytes(message.data(), &out, sizeof out);

        out.checksum_value = net::internet_checksum_value(message.data(), request.length);

        copy_bytes(message.data(), &out, sizeof out);

        return request.length;
    }

    namespace {
        void handle_frag_needed(const net::protocol_packet& packet) {
            constexpr u32 icmp_length = sizeof(icmp_header);

            if (packet.payload.length < icmp_length + sizeof(ipv4_header))
                return;

            if (net::internet_checksum_value(packet.payload, packet.payload.length) != 0)
                return;

            const icmp_header header = packet.payload.slice<icmp_header>();

            if (header.type.get() != icmp_type::destination_unreachable ||
                header.code != 4)
                return;

            u8 mtu_bytes[2]{};

            if (!packet.payload.peek(6, mtu_bytes, 2))
                return;

            const u16 mtu =
                static_cast<u16>((static_cast<u16>(mtu_bytes[0]) << 8) | mtu_bytes[1]);
            if (mtu == 0)
                return;

            const u32 quoted = icmp_length;

            u8 version_ihl = 0;
            u8 protocol    = 0;
            u8 source[4]{};
            u8 destination[4]{};

            if (!packet.payload.peek(quoted, &version_ihl, 1) ||
                !packet.payload.peek(quoted + 9, &protocol, 1) ||
                !packet.payload.peek(quoted + 12, source, 4) ||
                !packet.payload.peek(quoted + 16, destination, 4))
                return;

            if ((version_ihl >> 4) != 4)
                return;

            const u32 ihl = static_cast<u32>(version_ihl & 0x0f) * 4;

            if (ihl < sizeof(ipv4_header) || packet.payload.length < quoted + ihl)
                return;

            const auto id = astia::mapper<net::protocol_id, ip_protocol>::from(
                static_cast<ip_protocol>(protocol));
            if (!id)
                return;

            // Only TCP consumes PMTU feedback today, but the registry keeps
            // the door open for UDP or future transports.
            net::path_mtu(
                id.value,
                net::address::from_address(net::address_family::inet, source, 4),
                net::address::from_address(net::address_family::inet, destination, 4),
                mtu);
        }
    } // namespace

    void icmp_protocol::receive(const net::protocol_packet& packet) {
        if (packet.egress == nullptr || !packet.link_source.valid())
            return;

        if (packet.source.family != net::address_family::inet ||
            packet.source.length != ipv4_address::size ||
            packet.destination.family != net::address_family::inet ||
            packet.destination.length != ipv4_address::size)
            return;

        if (packet.payload.length >= sizeof(icmp_header)) {
            const icmp_header header = packet.payload.slice<icmp_header>();

            if (header.type.get() == icmp_type::destination_unreachable) {
                handle_frag_needed(packet);

                return;
            }
        }

        bool expected = false;

        if (!atomic_ref<bool>(reply_busy)
                 .compare_exchange_strong(expected, true, memory_order::acq_rel,
                                          memory_order::acquire))
            return;

        net::packet_builder builder(reply_buffer, sizeof reply_buffer);
        u8*                 message = builder.prepend(packet.payload.length);

        if (message != nullptr) {
            const usz length = build_echo_reply(packet.payload,
                                                span<u8>(message, packet.payload.length));
            if (length != 0) {
                net::protocol_tx request{};

                request.egress           = net::link_ref::of(*packet.egress);
                request.link_destination = packet.link_source;
                request.source           = packet.destination;
                request.destination      = packet.source;
                request.upper            = net::protocol_id::icmp;
                request.builder          = &builder;
                request.depth            = packet.depth + 1;

                // RX context cannot co_await; the Ethernet link completes
                // synchronously, so driving the chain once is enough.
                auto operation = net::tx(net::protocol_id::ipv4, request);

                if (operation.valid())
                    operation.resume();
            }
        }

        atomic_ref<bool>(reply_busy).store(false, memory_order::release);
    }
} // namespace astia::ip
