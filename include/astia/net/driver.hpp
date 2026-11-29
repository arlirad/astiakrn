#pragma once

#include <astia/core/task.hpp>
#include <astia/mm/shptr.hpp>
#include <astia/net.hpp>
#include <astia/net/link.hpp>
#include <astia/net/netdev.hpp>

namespace astia::net {
    /// Opaque owner of a driver registration.  The net subsystem never
    /// interprets the identity; the module layer installs hooks that map it to
    /// a module reference so a bind cannot outlive the driver's image.
    struct driver_owner {
        astia::u64 identity   = 0;
        astia::u64 generation = 0;
        bool       module     = false;
    };

    using driver_owner_resolver = driver_owner (*)();
    using driver_owner_acquire  = bool (*)(driver_owner);
    using driver_owner_release  = void (*)(driver_owner);

    struct driver_lifetime_hooks {
        driver_owner_resolver resolve = nullptr;
        driver_owner_acquire  acquire = nullptr;
        driver_owner_release  release = nullptr;
    };

    /// Installs the owner-resolution and reference hooks.  Called once by the
    /// module layer before any module registers a driver.
    void set_driver_lifetime_hooks(const driver_lifetime_hooks& hooks);

    /// Creates the L2 implementation for a netdev.  create() returns a link
    /// already associated with the device; destroy() detaches it.  Both are
    /// task-shaped and must not be called with the bus lock held.
    class driver {
        public:
        virtual ~driver() = default;

        virtual bool match(const netdev& device) const = 0;
        virtual core::task<mm::shptr<link>>
        create(netdev& device, const mm::shptr<netdev>& reference) = 0;
        virtual core::task<void> destroy(link& value)              = 0;

        /// Synchronous teardown used from module fini context.  Must not
        /// suspend or wait for hardware; it only detaches and releases the
        /// link's software state.
        virtual void destroy_now(link& value) = 0;
    };

    core::task<bool> register_driver(driver& driver);
    /// Fini-context variant: unbinds and removes the driver without waiting.
    void unregister_driver_now(driver& driver);
} // namespace astia::net
