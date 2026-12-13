#include <astia/core/task.hpp>
#include <astia/log.hpp>
#include <astia/module.hpp>

#include "hwsim.hpp"
#include "netlink.hpp"

namespace {
    using logs = astia::log::context<"wifi">;
} // namespace

astia::core::task<void> module_main() {
    if (!astia::wifi::register_device(astia::wifi::simulated_device())) {
        logs::error("device registration failed");

        co_return astia::error_t::enodev;
    }

    if (!astia::wifi::netlink_init()) {
        logs::error("netlink registration failed");

        co_return astia::error_t::eio;
    }

    logs::info("ready devices=%u", static_cast<unsigned>(astia::wifi::device_count()));

    co_return astia::error_t::enone;
}
