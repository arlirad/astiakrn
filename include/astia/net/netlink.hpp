#pragma once

#include <astia/common.hpp>
#include <astia/span.hpp>

namespace astia::net {
    /*
     * Extension point for subsystem-owned netlink message types.
     *
     * The core keeps the framing (header, bounded payload, dump termination,
     * ERROR replies) and a bounded table of families.  A module registers one
     * entry per message type: a dump filler, a mutation handler, or both.
     */

    /// Writes the payload of one dump row.  `index` counts rows from zero;
    /// return 0 to end the dump, or the payload length written to `payload`.
    using netlink_fill_fn = i32 (*)(void* context, u16 type, usz index, span<u8> payload);

    /// Handles a non-dump request.  Returns 0 for success or a negative errno;
    /// the core answers with an ERROR message carrying the code.
    using netlink_mutate_fn = i32 (*)(void* context, u16 type, span<const u8> body);

    struct netlink_family {
        u16               type    = 0;
        void*             context = nullptr;
        netlink_fill_fn   fill    = nullptr;
        netlink_mutate_fn mutate  = nullptr;
    };

    /// Largest payload the core hands to a dump filler.
    inline constexpr usz netlink_payload_max = 256;

    /// Register one message type.  Registration normally happens while a module
    /// initializes, before any socket can race with it.  False when the type is
    /// zero, already taken, lacks a handler, or the table is full.
    bool netlink_register_family(const netlink_family& family);

    /// Drop the registration for `type`, if any.
    void netlink_unregister_family(u16 type);
} // namespace astia::net
