#pragma once

#include <astia/net/link.hpp>

namespace astia::ip {
    /// Create the IPv4 loopback device (`lo`, 127.0.0.1/8) on first call.
    /// Idempotent; false when the device could not be registered.
    bool ensure_loopback();

    /// Detach and unregister the loopback device during module teardown.
    void remove_loopback();

    /// The loopback link, or nullptr when it has not been created.
    net::link* loopback_link();
} // namespace astia::ip
