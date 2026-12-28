#pragma once

#include <astia/dev/blk/cache.hpp>
#include <astia/di/failure.hpp>
#include <astia/di/scope.hpp>
#include <astia/evt/mediator.hpp>
#include <astia/hw/bus.hpp>
#include <astia/hw/driver.hpp>
#include <astia/hw/mmio_window.hpp>
#include <astia/hw/pci.hpp>
#include <astia/hw/platform.hpp>
#include <astia/net/registry.hpp>

#include <type_traits>

namespace astia::dev::blk {
    class partitioner;
}

namespace astia::net {
    struct address_helper_state;
    struct driver_state;
    struct link_state;
    struct neighbour_state;
    struct protocol_state;
}

namespace astia::fs {
    struct fs_state;
}

namespace astia::io::aio {
    struct aio_state;
}

namespace astia::dev {
    struct dev_state;
}

namespace astia::di {
    struct context;
    extern context* active_context;

    using kernel_context_base = context_base<
        singleton<astia::dev::blk::cache>, singleton<evt::mediator>,
        singleton<hw::bus_topology>, singleton<hw::driver_registry>,
        singleton<hw::pci_registry>, singleton<hw::platform_registry>,
        singleton<hw::mmio_window_allocator>, singleton<astia::net::registry>,
        owned<singleton<astia::net::link_state>>,
        owned<singleton<astia::net::protocol_state>>,
        owned<singleton<astia::net::neighbour_state>>,
        owned<singleton<astia::net::address_helper_state>>,
        owned<singleton<astia::net::driver_state>>, owned<singleton<astia::fs::fs_state>>,
        owned<singleton<astia::io::aio::aio_state>>,
        owned<singleton<astia::dev::dev_state>>,
        owned<singleton<astia::dev::blk::partitioner>>>;

    /// Kernel-wide dependency bundle for a kernel entry point.
    struct context : kernel_context_base {
        using base = kernel_context_base;

        template <typename Service>
        decltype(auto) resolve() {
            if constexpr (std::is_same_v<Service, context>)
                return this;
            else
                return base::template resolve<Service>();
        }
    };

    inline void install(context& value) noexcept {
        active_context = &value;
    }

    inline context& current() noexcept {
        if (active_context == nullptr)
            fail("context is not installed");

        return *active_context;
    }
} // namespace astia::di
