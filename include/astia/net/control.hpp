#pragma once

#include <astia/common.hpp>
#include <astia/net.hpp>
#include <astia/net/link.hpp>
#include <astia/net/netdev.hpp>
#include <astia/span.hpp>

namespace astia::net {
    /// One row of the live interface table.  The name is NUL-terminated and
    /// bounded by the same limit as the userspace ABI.  `index` is the
    /// one-based position in the live registry (and therefore can change when
    /// another device unregisters).
    struct interface_snapshot {
        static constexpr u32 name_capacity = 16;

        u32          index = 0;
        link_kind    kind  = link_kind::unspecified;
        u32          flags = 0;
        u16          mtu   = 0;
        char         name[name_capacity]{};
        link_address hardware{};
    };

    /// One protocol address attached to an interface.
    struct address_snapshot {
        static constexpr u32 name_capacity    = 16;
        static constexpr u32 address_capacity = 16;

        u32         index = 0;
        char        name[name_capacity]{};
        protocol_id protocol = protocol_id::none;
        u8          prefix   = 0;
        u8          length   = 0;
        u8          bytes[address_capacity]{};
    };

    /// Live table sizes.  They count registered net devices, not links that
    /// happen to be bound at the moment.
    u32 interface_count();
    u32 address_count();

    /// Copy up to the destination capacity; returns the number written.
    u32 snapshot_interfaces(span<interface_snapshot> out);
    u32 snapshot_addresses(span<address_snapshot> out);

    netdev* find_device(const char* name);
    netdev* find_device(u32 index);

    long set_admin_up(netdev& device, bool up);
    long set_mtu(netdev& device, u16 mtu);

    /// Replace every address of `protocol` on the device with `address`.
    /// This is the control-plane operation; the link keeps its multi-address
    /// table for future use.
    long set_address(netdev& device, protocol_id protocol, span<const u8> address,
                     u8 prefix = 0);

    /// Remove one exact address, or every address of the protocol.
    long clear_address(netdev& device, protocol_id protocol, span<const u8> address);
    long clear_protocol_addresses(netdev& device, protocol_id protocol);

    /// Update the prefix of every address of `protocol`.
    long set_prefix(netdev& device, protocol_id protocol, u8 prefix);

    bool has_address(const netdev& device, protocol_id protocol);
} // namespace astia::net
