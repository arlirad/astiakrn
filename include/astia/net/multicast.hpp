#pragma once

#include <astia/common.hpp>
#include <astia/net/link.hpp>

namespace astia::net {
    /// One IPv4 multicast group joined on one link.  The registry is the
    /// single source of truth shared by the layers: IPv4 accepts a datagram
    /// addressed to a joined group, Ethernet accepts its frame, and IGMP
    /// reports and leaves it.
    ///
    /// Memberships are counted per link and group: joining twice needs two
    /// leaves.  A detached link handle simply stops matching.
    struct multicast_change {
        link_ref handle{};
        u32      group  = 0;     ///< IPv4 address, host order
        bool     joined = false; ///< true on the first join, false on the last leave
    };

    /// Called outside the registry lock after the first join or the last
    /// leave, so IGMP can report or leave the group.
    using multicast_change_fn = void (*)(const multicast_change& value);

    /// Installs the notification hook; `nullptr` clears it.
    void set_multicast_change(multicast_change_fn fn);

    /// Joins `group` on `handle`.  False when the registry is full.
    bool join_multicast(link_ref handle, u32 group);

    /// Leaves one membership.  False when it was not held.
    bool leave_multicast(link_ref handle, u32 group);

    /// True while `group` has a membership on `handle`.
    bool multicast_joined(link_ref handle, u32 group);

    /// True when `handle` has any membership (drives the Ethernet RX filter).
    bool multicast_any(link_ref handle);

    /// Copies the groups joined on `handle`, up to `capacity`; returns the
    /// number written.
    u32 multicast_groups(link_ref handle, u32* groups, u32 capacity);

    /// Ethernet destination for an IPv4 multicast group: 01:00:5e followed
    /// by the low 23 bits of the address.
    void multicast_mac(u32 group, u8 out[6]);
} // namespace astia::net
