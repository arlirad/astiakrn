#include <astia/core/task.hpp>
#include <astia/log.hpp>
#include <astia/module.hpp>

#include "../intel8265/driver.hpp"
#include "hwsim.hpp"
#include "netlink.hpp"
#include "rtl8188cu/driver.hpp"

namespace {
    using logs = astia::log::context<"wifi">;

    void mark(const char* text) {
        logs::info("%s", text);
        astia::log::flush();
    }
} // namespace

astia::core::task<void> module_main() {
    mark("enter");

    if (!astia::wifi::register_device(astia::wifi::simulated_device())) {
        logs::error("device registration failed");

        co_return astia::error_t::enodev;
    }

    mark("hwsim registered");

    if (!astia::wifi::netlink_init()) {
        logs::error("netlink registration failed");

        co_return astia::error_t::eio;
    }

    mark("netlink registered");

    if (!astia::intel8265::init()) {
        logs::error("intel8265 registration failed");

        co_return astia::error_t::eio;
    }

    mark("intel8265 registered");

    if (!co_await astia::rtl8188cu::init()) {
        logs::error("rtl8188cu registration failed");

        co_return astia::error_t::eio;
    }

    mark("rtl8188cu registered");

    logs::info("ready devices=%u", static_cast<unsigned>(astia::wifi::device_count()));

    co_return astia::error_t::enone;
}
