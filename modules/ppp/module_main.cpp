#include <astia/log.hpp>
#include <astia/module.hpp>

#include "netlink.hpp"
#include "session.hpp"

namespace {
    using logs = astia::log::context<"ppp">;

    // The async module ABI runs fini handlers synchronously inside the exit
    // task, so teardown must not suspend.
    [[gnu::destructor]] void module_exit_now() {
        if (astia::ppp::session_active()) {
            // The session thread still runs this module's code.
            (void) astia::module::make_resident();

            return;
        }

        astia::ppp::netlink_shutdown();
    }
} // namespace

astia::core::task<void> module_main() {
    if (!astia::ppp::netlink_init()) {
        logs::error("netlink registration failed");

        co_return astia::error_t::eio;
    }

    logs::info("ready");

    co_return astia::error_t::enone;
}
