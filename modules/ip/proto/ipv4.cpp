#include "ipv4.hpp"

#include <astia/atomic.hpp>
#include <astia/net/checksum.hpp>
#include <astia/net/multicast.hpp>

#include "../headers/ipv4.hpp"
#include "../raw/raw_table.hpp"
#include "icmp.hpp"
#include "mapping.hpp"

namespace astia::ip {
    namespace {
        /// Identification shared by the fragments of one datagram.  A plain
        /// counter is enough: the receiver keys a set by (src, dst, protocol,
        /// id), and 16 bits wrap long after a datagram's fragments arrive.
        u16 identification_counter = 0;

        u16 next_identification() {
            return astia::atomic_ref<u16>(identification_counter)
                .fetch_add(1u, astia::memory_order::relaxed);
        }

        /// Byte copy for packet buffers, which are not aligned for the header
        /// types (astiakrn#1322): never cast them to a struct pointer.
        void copy_bytes(u8* destination, const void* source, usz count) {
            const auto* from = static_cast<const u8*>(source);

            for (usz index = 0; index < count; ++index) {
                destination[index] = from[index];
            }
        }
    } // namespace

    net::protocol_id ipv4_protocol::id() const {
        return net::protocol_id::ipv4;
    }

    void ipv4_protocol::deliver(const net::protocol_packet& packet,
                                const ipv4_header&          header,
                                const net::packet_view&     payload) {
        const auto protocol =
            mapper<net::protocol_id, ip_protocol>::from(header.protocol.get());

        // Nothing will consume it: tell the sender instead of dropping it
        // silently (RFC 792, protocol unreachable).
        if (!protocol.has_value || !net::has_protocol(protocol.value)) {
            send_icmp_error(*packet.egress, packet.link_source, header, payload,
                            icmp_type::destination_unreachable, 2);

            return;
        }

        // Raw sockets see a copy of the datagram before the typed handler.
        raw_deliver(header, payload);

        net::protocol_packet next{};

        next.egress      = packet.egress;
        next.link_source = packet.link_source;
        next.source      = net::address::from_address(
            net::address_family::inet, header.source.bytes(), ipv4_address::size);
        next.destination = net::address::from_address(
            net::address_family::inet, header.destination.bytes(), ipv4_address::size);
        next.payload = payload;
        next.depth   = packet.depth + 1;

        net::rx(protocol.value, next);
    }

    void ipv4_protocol::receive(const net::protocol_packet& packet) {
        if (packet.egress == nullptr || packet.payload.length < sizeof(ipv4_header))
            return;

        const ipv4_header header = packet.payload.slice<ipv4_header>();

        const u8  version       = static_cast<u8>(header.version_ihl >> 4);
        const usz header_length = static_cast<usz>(header.version_ihl & 0x0f) * 4;
        const usz total_length  = header.total_length.value();

        if (version != 4 || header_length < sizeof(ipv4_header) ||
            total_length < header_length)
            return;

        if (packet.payload.length < total_length)
            return;

        if (net::internet_checksum_value(packet.payload, header_length) != 0)
            return;

        const span<const u8> destination(header.destination.bytes(), ipv4_address::size);

        // BOOTP/DHCP runs before the interface owns the offered address and
        // answers through the limited broadcast address; both must reach UDP.
        bool broadcast   = true;
        bool unspecified = true;

        for (u32 byte = 0; byte < destination.size(); ++byte) {
            broadcast   = broadcast && destination[byte] == 0xff;
            unspecified = unspecified && destination[byte] == 0x00;
        }

        // Loopback traffic was routed locally by construction, so the
        // interface does not need to own the destination address.
        const bool loopback = packet.egress->kind() == net::link_kind::loopback;

        const bool owned =
            packet.egress->contains_address(net::protocol_id::ipv4, destination);

        // A DHCP server may answer a DISCOVER with a unicast OFFER to the
        // address it is about to assign, before that address exists on the
        // interface.  DHCP clients bind the client port and must see it.
        bool dhcp_client = false;

        if (!owned && header.protocol.get() == ip_protocol::udp &&
            total_length >= header_length + 8) {
            const net::packet_view ports =
                packet.payload.slice(static_cast<u32>(header_length + 2), 2);

            u8 bytes[2]{};

            if (ports.length == 2 && ports.copy_to(bytes, sizeof bytes))
                dhcp_client = bytes[0] == 0 && bytes[1] == 68;
        }

        // Multicast reaches the host when it is link-local control traffic
        // (224.0.0.0/24, IGMP and the all-hosts group included) or a group it
        // joined through the multicast registry.
        bool multicast = false;

        if (destination.size() == ipv4_address::size && (destination[0] & 0xf0) == 0xe0) {
            const u32 group = (static_cast<u32>(destination[0]) << 24) |
                              (static_cast<u32>(destination[1]) << 16) |
                              (static_cast<u32>(destination[2]) << 8) | destination[3];

            multicast = (group & 0xffffff00u) == 0xe0000000u ||
                        net::multicast_joined(net::link_ref::of(*packet.egress), group);
        }

        if (!broadcast && !unspecified && !loopback && !owned && !dhcp_client &&
            !multicast)
            return;

        const net::packet_view body =
            packet.payload.slice(static_cast<u32>(header_length),
                                 static_cast<u32>(total_length - header_length));

        // A zero TTL cannot be delivered; a router reports it, and the host
        // does too for the first fragment (later ones carry no header).
        if (header.ttl == 0) {
            if ((header.flags_fragment.get() & 0x1fff) == 0)
                send_icmp_error(*packet.egress, packet.link_source, header, body,
                                icmp_type::time_exceeded, 0);

            return;
        }

        // A fragment is anything with the more-fragments bit or a non-zero
        // offset; the reassembly table hands the whole datagram back.
        if ((header.flags_fragment.get() & 0x3fff) != 0) {
            (void) _reassembly.receive(
                header, body,
                [this, &packet](const ipv4_address& source, const ipv4_address& target,
                                u8 protocol_number, span<const u8> datagram) {
                    net::packet_view view{};

                    view.first  = datagram;
                    view.length = static_cast<u32>(datagram.size());

                    ipv4_header reassembled{};

                    reassembled.version_ihl  = 0x45;
                    reassembled.total_length = static_cast<u16>(
                        sizeof(ipv4_header) + static_cast<u32>(datagram.size()));
                    reassembled.ttl         = 64;
                    reassembled.protocol    = static_cast<ip_protocol>(protocol_number);
                    reassembled.source      = source;
                    reassembled.destination = target;

                    deliver(packet, reassembled, view);
                });

            return;
        }

        deliver(packet, header, body);
    }

    core::task<void> ipv4_protocol::send(const net::protocol_tx& request) {
        if (request.token.canceled())
            co_return error_t::ecanceled;

        if (!request.egress || request.builder == nullptr ||
            request.source.family != net::address_family::inet ||
            request.source.length != ipv4_address::size ||
            request.destination.family != net::address_family::inet ||
            request.destination.length != ipv4_address::size)
            co_return error_t::einval;

        const auto protocol = mapper<ip_protocol, net::protocol_id>::from(request.upper);

        if (!protocol.has_value)
            co_return error_t::einval;

        net::link_lease egress = net::resolve_link(request.egress);
        if (!egress)
            co_return error_t::enodev;

        u8* header_bytes = request.builder->prepend(sizeof(ipv4_header));
        if (header_bytes == nullptr)
            co_return error_t::e2big;

        ipv4_header header{};

        header.version_ihl  = 0x45;
        header.total_length = static_cast<u16>(request.builder->length());
        header.ttl          = request.ttl;
        header.protocol     = protocol.value;

        // PMTU discovery needs DF so routers report fragmentation-needed
        // instead of silently fragmenting.  Only TCP consumes the feedback
        // today; everything else is fragmented here.
        if (request.upper == net::protocol_id::tcp)
            header.flags_fragment = 0x4000;

        header.source      = ipv4_address::from_bytes(request.source.bytes);
        header.destination = ipv4_address::from_bytes(request.destination.bytes);

        const u16 mtu = egress->maximum_transfer_unit().value;

        const span<const u8> built = request.builder->data();

        if (built.size() <= mtu) {
            header.checksum_value = 0;

            copy_bytes(header_bytes, &header, sizeof header);

            header.checksum_value =
                net::internet_checksum_value(header_bytes, sizeof header);

            copy_bytes(header_bytes, &header, sizeof header);

            co_return co_await egress->send(request.link_destination,
                                            net::protocol_id::ipv4, built, request.token);
        }

        if ((header.flags_fragment.get() & 0x4000) != 0)
            co_return error_t::e2big;

        const usz header_bytes_count = sizeof(ipv4_header);

        if (mtu <= header_bytes_count)
            co_return error_t::einval;

        // Fragment payloads are multiples of 8 bytes.
        const usz maximum = ((mtu - header_bytes_count) / 8) * 8;
        if (maximum == 0)
            co_return error_t::einval;

        u8* const frame = const_cast<u8*>(built.data());

        const usz payload_total  = built.size() - header_bytes_count;
        const u16 identification = next_identification();

        usz consumed = 0;

        while (consumed < payload_total) {
            usz chunk = payload_total - consumed;

            const bool last = chunk <= maximum;

            if (!last)
                chunk = maximum;

            // Slide this fragment's bytes behind the header.  Copying from
            // the front leaves the source of the later fragments untouched.
            for (usz index = 0; index < chunk; ++index) {
                frame[header_bytes_count + index] =
                    frame[header_bytes_count + consumed + index];
            }

            ipv4_header fragment = header;

            fragment.identification = identification;
            fragment.total_length   = static_cast<u16>(header_bytes_count + chunk);

            u16 flags = static_cast<u16>((consumed / 8) & 0x1fff);

            if (!last)
                flags |= 0x2000; // more fragments

            fragment.flags_fragment = flags;
            fragment.checksum_value = 0;

            copy_bytes(frame, &fragment, sizeof fragment);

            fragment.checksum_value =
                net::internet_checksum_value(frame, header_bytes_count);

            copy_bytes(frame, &fragment, sizeof fragment);

            const auto status = co_await egress->send(
                request.link_destination, net::protocol_id::ipv4,
                span<const u8>(frame, header_bytes_count + chunk), request.token);

            if (status != error_t::enone)
                co_return status;

            consumed += chunk;
        }

        co_return error_t::enone;
    }
} // namespace astia::ip
