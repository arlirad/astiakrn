#pragma once

#include <astia/api/errno.h>
#include <astia/common.hpp>
#include <astia/span.hpp>

namespace astia::net {
    /*
     * Extension point for subsystem-owned netlink message types.
     *
     * The core keeps the framing (header, bounded payload, dump termination,
     * ERROR replies) and a bounded table of families.  A module registers one
     * object per message type: a dump filler, a mutation handler, or both.
     */

    /// Largest payload the core hands to a dump filler.
    inline constexpr usz netlink_payload_max = 256;

    /// One message type owned by a subsystem.
    ///
    /// A family is an object, like the other kernel extension points
    /// (`fs::socketer`, `hw::driver`): the core stores its address in a
    /// bounded table and calls through it.  Override `type()` and one or both
    /// of `fill()`/`mutate()`.
    class netlink_family {
        public:
        virtual ~netlink_family() = default;

        /// Message type this family serves.  Must be non-zero and unique.
        virtual u16 type() const = 0;

        /// True when the type streams dump rows through `fill()`.
        virtual bool dumping() const {
            return false;
        }

        /// Write the payload of dump row `index` into `payload`.  Return the
        /// payload length, or 0 to end the dump.
        virtual i32 fill(usz index, span<u8> payload) {
            (void) index;
            (void) payload;

            return 0;
        }

        /// Handle a non-dump request.  Returns 0 for success or a negative
        /// errno; the core answers with an ERROR message carrying the code.
        virtual i32 mutate(span<const u8> body) {
            (void) body;

            return -EOPNOTSUPP;
        }
    };

    /// Register one message type.  Registration normally happens while a module
    /// initializes, before any socket can race with it.  False when the family
    /// is null, its type is zero, the type is already taken, or the table is
    /// full.
    bool register_netlink_family(netlink_family& family);

    /// Drop the registration for `family`, if any.
    void unregister_netlink_family(netlink_family& family);
} // namespace astia::net
