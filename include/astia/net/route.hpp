#pragma once

#include <astia/common.hpp>
#include <astia/net/address.hpp>
#include <astia/net/link.hpp>
#include <astia/optional.hpp>
#include <astia/span.hpp>

/*
 * One routing table per address family, deliberately protocol-neutral.
 *
 * A route names a destination prefix with a bounded address blob (the same
 * shape as address/protocol_address), an optional next-hop gateway, the
 * egress interface index, a table id and a metric.  Family-specific rules —
 * prefix width, broadcast classification and next-hop resolution (ARP vs
 * NDP) — are published by the protocol module through `net::address_helper`; the
 * table itself only does longest-prefix match and metric tie-breaking, so
 * every routed family shares it.
 *
 * Capacity is fixed: routes are inserted at control-plane time and looked up
 * from packet paths, where allocating is not an option.
 */

namespace astia::net {
    inline constexpr u32 route_capacity    = 64;
    inline constexpr u32 route_table_main  = 254;
    inline constexpr u32 route_table_local = 255;

    enum route_flag : u8 {
        route_onlink    = 1u << 0, // destination is directly reachable
        route_reject    = 1u << 1, // answer unreachable, do not transmit
        route_blackhole = 1u << 2, // drop silently
    };

    /// One installed route.  `destination_length` is in bits and zero names
    /// the default route; an invalid `gateway` means the destination is
    /// on-link (or the route is a reject/blackhole).
    struct route {
        address destination{};
        address gateway{};
        u8      destination_length = 0;
        u8      flags              = 0;
        u32     index              = 0; // egress interface index
        u32     table              = route_table_main;
        u32     metric             = 0;
    };

    /// What a packet path needs after a lookup: where to send it and through
    /// which next hop.  An invalid `gateway` means on-link delivery.
    struct resolved_route {
        address gateway{};
        u8      flags  = 0;
        u32     index  = 0;
        u32     table  = route_table_main;
        u32     metric = 0;
    };

    /// Where a destination should leave the stack.  `next_hop` is the address
    /// neighbour discovery must resolve: the gateway when the route has one,
    /// otherwise the destination itself.  `reject` is set for reject and
    /// blackhole routes; callers stop before discovery.  `egress` is a handle
    /// that must be re-resolved at use time; it fails cleanly if the device
    /// detaches between selection and transmission.
    struct route_decision {
        link_ref egress{};
        address  next_hop{};
        address  source{};
        bool     reject = false;
    };

    /// Address width in bytes for a family this table understands (0 when it
    /// does not route that family).
    u8 route_address_bytes(address_family family);

    /// Pick the egress link, source address and next hop for `destination`.
    /// Installed routes win; when none matches, the historical behaviour of
    /// using the first link with an address of that family is kept so an
    /// unconfigured stack still works.  Empty when there is no usable egress.
    optional<route_decision> select_route(const address& destination);

    /// Install or replace a route.  The identity is
    /// (family, table, destination/prefix, metric, index); installing the
    /// same identity again updates its gateway and flags.  False when the
    /// route is malformed or the table is full.
    bool add_route(const route& value);

    /// Remove the route with the same identity.  False when none matches.
    bool remove_route(const route& value);

    /// Longest-prefix match inside one table.  Metric breaks ties, then the
    /// interface index, so the answer is deterministic for equal prefixes.
    optional<resolved_route> lookup_route(address_family family,
                                          span<const u8> destination,
                                          u32            table = route_table_main);

    /// Drop every route whose egress interface index is `index`.  Called when
    /// an interface disappears so a later lookup cannot bind the stale index
    /// to a different device.
    void forget_routes(u32 index);

    /// Copy the route at `index` (dump order), false when out of range.
    bool route_at(u32 index, route& out);

    u32 route_count();

    /// Drop every route; tests and table resets only.
    void clear_routes();
} // namespace astia::net
