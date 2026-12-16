#pragma once

#include <astia/common.hpp>

namespace astia::hw {
    class device;

    /// Lifecycle facts the driver registry publishes to interested
    /// subsystems.
    enum class device_event_kind : u8 {
        /// A device was offered to the registry and no driver took it, so
        /// userspace may need to load the module that provides one.
        available,
    };

    /// One event.  `target` is borrowed and stays valid for the duration of
    /// the synchronous listener call.
    struct device_event {
        device_event_kind kind   = device_event_kind::available;
        const device*     target = nullptr;
    };

    using device_event_listener = void (*)(const device_event&);

    /// Bounded listener set.  Registration happens at init, before devices
    /// are enumerated; listeners run synchronously in the caller's context.
    inline constexpr usz device_event_listener_capacity = 8;

    /// Add one listener.  False when it is null, already registered, or the
    /// set is full.
    bool register_device_event_listener(device_event_listener listener);

    /// Drop one listener, if registered.
    void unregister_device_event_listener(device_event_listener listener);
} // namespace astia::hw
