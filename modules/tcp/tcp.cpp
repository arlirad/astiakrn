#include "proto/tcp.hpp"

#include <astia/core/task.hpp>
#include <astia/log.hpp>
#include <astia/module.hpp>
#include <astia/net/events.hpp>
#include <astia/net/protocol.hpp>

#include "socketer.hpp"

namespace {
    using logs = astia::log::context<"tcp">;

    astia::tcp::tcp_protocol protocol{};
    astia::tcp::socketer     socketer{protocol};

    astia::core::hook::outcome link_unbound(astia::net::link_ref egress) {
        protocol.link_down(egress);

        return astia::core::hook::outcome::pass;
    }

    // The async module ABI runs fini handlers synchronously inside the exit
    // task, so teardown must not suspend.
    [[gnu::destructor]] void module_exit_now() {
        astia::net::events::link_unbound::remove_quiesced("tcp");
        astia::fs::unregister_socketer(socketer);
        astia::net::unregister_protocol(protocol);
    }
} // namespace

astia::core::task<void> module_main() {
    if (!astia::net::events::link_unbound::add("tcp", astia::core::hook::priority::normal,
                                               &link_unbound) ||
        !astia::fs::register_socketer(socketer) ||
        !astia::net::register_protocol(protocol)) {
        logs::error("TCP protocol registration failed");

        co_return astia::error_t::eaddrinuse;
    }

    logs::info("socketer registered");
    logs::info("ready");
    logs::info("diag build readv/recv markers");

    co_return astia::error_t::enone;
}
