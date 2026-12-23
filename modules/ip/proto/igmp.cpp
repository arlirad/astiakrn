#include "igmp.hpp"

#include <astia/net/builder.hpp>
#include <astia/net/checksum.hpp>
#include <astia/net/multicast.hpp>

#include "../headers/igmp.hpp"
#include "../headers/ipv4.hpp"

namespace astia::ip {
    namespace {
        constexpr u32 all_hosts   = 0xe0000001u;
        constexpr u32 all_routers = 0xe0000002u;

        /// Groups answered immediately on a query are few; a full snapshot
        /// beyond this many joined groups is simply truncated.
        constexpr u32 report_batch = 16;

        /// Byte copy for packet buffers, which are not aligned for the header
        /// types (astiakrn#1322): never cast them to a struct pointer.
        void copy_bytes(u8* destination, const void* source, usz count) {
            const auto* from = static_cast<const u8*>(source);

            for (usz index = 0; index < count; ++index) {
                destination[index] = from[index];
            }
        }
    } // namespace

    net::protocol_id igmp_protocol::id() const {
        return net::protocol_id::igmp;
    }

    void igmp_protocol::transmit(net::link& egress, igmp_type type, ipv4_address group,
                                 ipv4_address destination, u8 max_response) {
        net::protocol_address assigned{};

        if (!egress.protocol_address_at(net::protocol_id::ipv4, 0, assigned))
            return;

        u8 storage[sizeof(ipv4_header) + sizeof(igmp_header)]{};

        net::packet_builder builder(storage, sizeof storage);
        u8*                 bytes = builder.prepend(sizeof(igmp_header));

        if (bytes == nullptr)
            return;

        igmp_header header{};

        header.type         = type;
        header.max_response = max_response;
        header.group        = group;

        copy_bytes(bytes, &header, sizeof header);

        header.checksum_value = net::internet_checksum_value(bytes, sizeof(igmp_header));

        copy_bytes(bytes, &header, sizeof header);

        const net::address link_destination =
            egress.multicast_address(destination.value());

        if (!link_destination.valid())
            return;

        net::protocol_tx request{};

        request.egress           = net::link_ref::of(egress);
        request.link_destination = link_destination;
        request.source           = net::address::from_address(net::address_family::inet,
                                                              assigned.bytes, assigned.length);
        request.destination      = net::address::from_address(
            net::address_family::inet, destination.bytes(), ipv4_address::size);
        request.upper   = net::protocol_id::igmp;
        request.ttl     = 1;
        request.builder = &builder;

        // RX context cannot co_await; the Ethernet link completes
        // synchronously, so driving the chain once is enough.
        auto operation = net::tx(net::protocol_id::ipv4, request);

        if (operation.valid())
            operation.resume();
    }

    void igmp_protocol::receive(const net::protocol_packet& packet) {
        if (packet.egress == nullptr || packet.payload.length < sizeof(igmp_header))
            return;

        const igmp_header header = packet.payload.slice<igmp_header>();

        if (net::internet_checksum_value(packet.payload, sizeof(igmp_header)) != 0)
            return;

        if (header.type.get() != igmp_type::membership_query)
            return;

        const net::link_ref handle = net::link_ref::of(*packet.egress);

        const u32 group = header.group.value();

        if (group != 0) {
            if (net::multicast_joined(handle, group))
                transmit(*packet.egress, igmp_type::v2_membership_report,
                         ipv4_address(group), ipv4_address(group), header.max_response);

            return;
        }

        // General query: report every group joined on this link.
        u32       groups[report_batch]{};
        const u32 count = net::multicast_groups(handle, groups, report_batch);

        for (u32 index = 0; index < count; ++index) {
            transmit(*packet.egress, igmp_type::v2_membership_report,
                     ipv4_address(groups[index]), ipv4_address(groups[index]),
                     header.max_response);
        }
    }

    void igmp_protocol::membership_changed(const net::multicast_change& value) {
        net::link_lease egress = net::resolve_link(value.handle);
        if (!egress)
            return;

        if (value.joined) {
            transmit(*egress, igmp_type::v2_membership_report, ipv4_address(value.group),
                     ipv4_address(value.group));

            return;
        }

        // The all-hosts group is never left on the wire (RFC 2236).
        if (value.group == all_hosts)
            return;

        transmit(*egress, igmp_type::leave_group, ipv4_address(value.group),
                 ipv4_address(all_routers));
    }
} // namespace astia::ip
