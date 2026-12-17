#pragma once

namespace astia::ppp {
    /// Register the PPP netlink message types.
    bool netlink_init();

    /// Drop them again (module unload).
    void netlink_shutdown();
} // namespace astia::ppp
