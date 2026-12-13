#include <astia/core/task.hpp>
#include <astia/log.hpp>
#include <astia/module.hpp>
#include <astia/net/neighbour.hpp>
#include <astia/net/protocol.hpp>
#include <astia/net/registry.hpp>

#include "discoverers/arp.hpp"
#include "loopback.hpp"
#include "proto/icmp.hpp"
#include "proto/igmp.hpp"
#include "proto/ipv4.hpp"
#include "raw/raw_socketer.hpp"
#include "types/address_helper.hpp"
#include "types/protocol.hpp"

namespace {
    using logs = astia::log::context<"ip">;

    astia::ip::ipv4_protocol  ipv4{};
    astia::ip::icmp_protocol  icmp{};
    astia::ip::igmp_protocol  igmp{};
    astia::ip::raw_socketer   raw_factory{};
    astia::ip::arp_protocol   arp{};
    astia::ip::arp_discoverer arp_discoverer{};

    // The kernel routes address families generically; this module owns the
    // IPv4 rules (width, broadcast, wildcard) and registers them.
    astia::ip::inet_address_helper inet_helper{};

    /// The multicast registry calls this outside its lock on a first join or
    /// last leave, so IGMP can put the change on the wire.
    void multicast_changed(const astia::net::multicast_change& value) {
        igmp.membership_changed(value);
    }

    // The async module ABI runs fini handlers synchronously inside the exit
    // task, so teardown must not suspend.
    [[gnu::destructor]] void module_exit_now() {
        astia::ip::remove_loopback();
        astia::net::unregister_address_helper(inet_helper);
        astia::net::unregister_protocol(ipv4);
        astia::net::unregister_protocol(icmp);
        astia::net::set_multicast_change(nullptr);
        astia::net::unregister_protocol(igmp);
        astia::fs::unregister_socketer(raw_factory);
        astia::net::unregister_protocol(arp);
        astia::net::unregister_discoverer(arp_discoverer);
    }
} // namespace

// IPv4 ingress for every link that translates its medium header to the
// canonical ipv4 protocol id.  Validated datagrams go through the generic
// protocol registry; ICMP and ARP register themselves, and ARP doubles as
// the IPv4 neighbour discoverer.
astia::core::task<void> module_main() {
    if (!astia::net::register_address_helper(inet_helper)) {
        logs::error("IPv4 address helper registration failed");

        co_return astia::error_t::eaddrinuse;
    }

    if (!astia::net::register_protocol(arp)) {
        astia::net::unregister_address_helper(inet_helper);
        logs::error("ARP protocol registration failed");

        co_return astia::error_t::eaddrinuse;
    }

    if (!astia::net::register_protocol(icmp)) {
        astia::net::unregister_address_helper(inet_helper);
        astia::net::unregister_protocol(arp);

        logs::error("ICMP protocol registration failed");

        co_return astia::error_t::eaddrinuse;
    }

    if (!astia::net::register_protocol(ipv4)) {
        astia::net::unregister_address_helper(inet_helper);
        astia::net::unregister_protocol(arp);
        astia::net::unregister_protocol(icmp);

        logs::error("IPv4 protocol registration failed");

        co_return astia::error_t::eaddrinuse;
    }

    if (!astia::net::register_protocol(igmp)) {
        astia::net::unregister_address_helper(inet_helper);
        astia::net::unregister_protocol(ipv4);
        astia::net::unregister_protocol(icmp);
        astia::net::unregister_protocol(arp);

        logs::error("IGMP protocol registration failed");

        co_return astia::error_t::eaddrinuse;
    }

    astia::net::set_multicast_change(multicast_changed);

    if (!astia::fs::register_socketer(raw_factory)) {
        astia::net::set_multicast_change(nullptr);
        astia::net::unregister_address_helper(inet_helper);
        astia::net::unregister_protocol(ipv4);
        astia::net::unregister_protocol(icmp);
        astia::net::unregister_protocol(arp);
        astia::net::unregister_protocol(igmp);

        logs::error("raw socket registration failed");

        co_return astia::error_t::eaddrinuse;
    }

    if (!astia::net::register_discoverer(arp_discoverer)) {
        astia::net::unregister_address_helper(inet_helper);
        astia::net::unregister_protocol(ipv4);
        astia::net::unregister_protocol(arp);
        astia::net::unregister_protocol(icmp);

        logs::error("ARP discoverer registration failed");

        co_return astia::error_t::enomem;
    }

    if (!astia::ip::ensure_loopback()) {
        logs::error("loopback device creation failed");

        co_return astia::error_t::enomem;
    }

    logs::info("ready");

    co_return astia::error_t::enone;
}
