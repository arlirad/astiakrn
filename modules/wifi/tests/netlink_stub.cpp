#include <astia/common.hpp>

namespace astia::net {
    /// The host unit exercises the simulated radio without the netlink core.
    bool broadcast_netlink_event(u16, const void*) {
        return false;
    }
} // namespace astia::net
