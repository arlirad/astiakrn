#include "ipv4.hpp"

#include <astia/net/checksum.hpp>

#include "../headers/ipv4.hpp"
#include "mapping.hpp"

namespace astia::ip {
    net::protocol_id ipv4_protocol::id() const {
        return net::protocol_id::ipv4;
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

        // Fragments need reassembly, which this first implementation omits.
        if ((static_cast<u16>(header.flags_fragment) & 0x3fffu) != 0)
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

        const bool owned = packet.egress->contains_address(
            net::protocol_id::ipv4, destination);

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

        if (!broadcast && !unspecified && !loopback && !owned && !dhcp_client)
            return;

        const auto protocol =
            mapper<net::protocol_id, ip_protocol>::from(header.protocol.get());

        if (!protocol.has_value)
            return;

        net::protocol_packet next{};

        next.egress      = packet.egress;
        next.link_source = packet.link_source;
        next.source      = net::address::from_address(
            net::address_family::inet, header.source.bytes(), ipv4_address::size);
        next.destination = net::address::from_address(
            net::address_family::inet, header.destination.bytes(), ipv4_address::size);
        next.payload =
            packet.payload.slice(static_cast<u32>(header_length),
                                 static_cast<u32>(total_length - header_length));
        next.depth = packet.depth + 1;

        net::rx(protocol.value, next);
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

        u8* header_bytes = request.builder->prepend(sizeof(ipv4_header));
        if (header_bytes == nullptr)
            co_return error_t::e2big;

        auto* header = reinterpret_cast<ipv4_header*>(header_bytes);

        *header              = {};
        header->version_ihl  = 0x45;
        header->total_length = static_cast<u16>(request.builder->length());
        header->ttl          = 64;
        header->protocol     = protocol.value;

        // PMTU discovery needs DF so routers report fragmentation-needed
        // instead of silently fragmenting.  Only TCP consumes the feedback
        // today; UDP keeps its current behaviour.
        if (request.upper == net::protocol_id::tcp)
            header->flags_fragment = 0x4000;

        header->source         = ipv4_address::from_bytes(request.source.bytes);
        header->destination    = ipv4_address::from_bytes(request.destination.bytes);
        header->checksum_value = 0;
        header->checksum_value =
            net::internet_checksum_value(header_bytes, sizeof *header);

        net::link_lease egress = net::resolve_link(request.egress);

        if (!egress)
            co_return error_t::enodev;

        co_return co_await egress->send(request.link_destination, net::protocol_id::ipv4,
                                        request.builder->data(), request.token);
    }
} // namespace astia::ip
