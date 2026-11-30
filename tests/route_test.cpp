#include <astia/api/netlink.h>
#include <astia/net/route.hpp>

#include "support/address_helper_host.hpp"
#include "support/test.hpp"

#include <atomic>
#include <cstring>
#include <thread>

namespace {
    using astia::net::address_family;
    using astia::net::resolved_route;
    using astia::net::route;
    using astia::net::route_blackhole;
    using astia::net::route_table_main;

    astia::span<const astia::u8> view(const astia::u8* data, astia::usz length) {
        return astia::span<const astia::u8>(data, length);
    }

    route ipv4_route(const astia::u8 destination[4], astia::u8 prefix,
                     astia::u8 gateway[4], astia::u32 index, astia::u32 metric = 0) {
        route value{};

        value.destination =
            astia::net::address::from_address(address_family::inet, destination, 4);
        value.destination_length = prefix;
        value.index              = index;
        value.metric             = metric;

        if (gateway != nullptr)
            value.gateway =
                astia::net::address::from_address(address_family::inet, gateway, 4);

        return value;
    }
} // namespace

ASTIA_TEST(route_longest_prefix_wins_over_default) {
    astia::net::clear_routes();

    const astia::u8 local[4]  = {192, 168, 1, 0};
    const astia::u8 host[4]   = {192, 168, 1, 77};
    const astia::u8 remote[4] = {10, 0, 0, 1};
    astia::u8       gw[4]     = {192, 168, 1, 1};

    ASTIA_CHECK(astia::net::add_route(ipv4_route(local, 24, nullptr, 1)));
    ASTIA_CHECK(astia::net::add_route(ipv4_route(remote, 0, gw, 2)));

    auto onlink = astia::net::lookup_route(address_family::inet, view(host, 4));

    ASTIA_CHECK(onlink.has_value);
    ASTIA_CHECK(onlink.value.index == 1);
    ASTIA_CHECK(!onlink.value.gateway.valid());

    const astia::u8 elsewhere[4] = {8, 8, 8, 8};
    auto via_gateway = astia::net::lookup_route(address_family::inet, view(elsewhere, 4));

    ASTIA_CHECK(via_gateway.has_value);
    ASTIA_CHECK(via_gateway.value.index == 2);
    ASTIA_CHECK(via_gateway.value.gateway.valid());
    ASTIA_CHECK(via_gateway.value.gateway.length == 4);
    ASTIA_CHECK(std::memcmp(via_gateway.value.gateway.bytes, gw, 4) == 0);

    astia::net::clear_routes();
}

ASTIA_TEST(route_metric_breaks_equal_prefix_ties) {
    astia::net::clear_routes();

    const astia::u8 destination[4] = {10, 0, 0, 0};
    const astia::u8 probe[4]       = {10, 0, 0, 9};
    astia::u8       slow_gw[4]     = {192, 168, 1, 1};
    astia::u8       fast_gw[4]     = {192, 168, 2, 1};

    route slow = ipv4_route(destination, 8, slow_gw, 1, 100);
    route fast = ipv4_route(destination, 8, fast_gw, 2, 10);

    ASTIA_CHECK(astia::net::add_route(slow));
    ASTIA_CHECK(astia::net::add_route(fast));

    auto chosen = astia::net::lookup_route(address_family::inet, view(probe, 4));

    ASTIA_CHECK(chosen.has_value);
    ASTIA_CHECK(chosen.value.index == 2);
    ASTIA_CHECK(chosen.value.metric == 10);

    astia::net::clear_routes();
}

ASTIA_TEST(route_families_stay_separate) {
    astia::net::clear_routes();

    const astia::u8 v4_destination[4] = {0, 0, 0, 0};
    const astia::u8 v4_probe[4]       = {1, 2, 3, 4};
    const astia::u8 v6_probe[16] = {0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};

    ASTIA_CHECK(astia::net::add_route(ipv4_route(v4_destination, 0, nullptr, 3)));

    ASTIA_CHECK(
        astia::net::lookup_route(address_family::inet, view(v4_probe, 4)).has_value);
    ASTIA_CHECK(
        !astia::net::lookup_route(address_family::inet6, view(v6_probe, 16)).has_value);

    astia::net::clear_routes();
}

ASTIA_TEST(route_remove_falls_back_to_the_next_match) {
    astia::net::clear_routes();

    const astia::u8 local[4] = {192, 168, 0, 0};
    const astia::u8 probe[4] = {192, 168, 0, 5};

    ASTIA_CHECK(astia::net::add_route(ipv4_route(local, 16, nullptr, 1)));
    ASTIA_CHECK(astia::net::add_route(ipv4_route(local, 24, nullptr, 2)));

    auto narrow = astia::net::lookup_route(address_family::inet, view(probe, 4));

    ASTIA_CHECK(narrow.has_value);
    ASTIA_CHECK(narrow.value.index == 2);

    ASTIA_CHECK(astia::net::remove_route(ipv4_route(local, 24, nullptr, 2)));

    auto wide = astia::net::lookup_route(address_family::inet, view(probe, 4));

    ASTIA_CHECK(wide.has_value);
    ASTIA_CHECK(wide.value.index == 1);

    astia::net::clear_routes();
}

ASTIA_TEST(route_rejects_malformed_entries) {
    astia::net::clear_routes();

    const astia::u8 destination[4] = {10, 0, 0, 0};
    astia::u8       gateway[4]     = {10, 0, 0, 1};

    ASTIA_CHECK(!astia::net::add_route(ipv4_route(destination, 33, nullptr, 1)));

    route bad_gateway = ipv4_route(destination, 8, gateway, 1);

    bad_gateway.gateway =
        astia::net::address::from_address(address_family::inet, gateway, 3);

    ASTIA_CHECK(!astia::net::add_route(bad_gateway));

    ASTIA_CHECK(!astia::net::add_route(ipv4_route(destination, 8, nullptr, 0)));

    route blackhole = ipv4_route(destination, 8, nullptr, 0);

    blackhole.flags = route_blackhole;

    ASTIA_CHECK(astia::net::add_route(blackhole));

    astia::net::clear_routes();
}

ASTIA_TEST(route_table_dump_copies_every_entry) {
    astia::net::clear_routes();

    const astia::u8 first[4]  = {10, 1, 0, 0};
    const astia::u8 second[4] = {10, 2, 0, 0};

    ASTIA_CHECK(astia::net::add_route(ipv4_route(first, 16, nullptr, 1)));
    ASTIA_CHECK(astia::net::add_route(ipv4_route(second, 16, nullptr, 2)));
    ASTIA_CHECK(astia::net::route_count() == 2);

    route value{};

    ASTIA_CHECK(astia::net::route_at(0, value));
    ASTIA_CHECK(value.index == 1);
    ASTIA_CHECK(astia::net::route_at(1, value));
    ASTIA_CHECK(value.index == 2);
    ASTIA_CHECK(!astia::net::route_at(2, value));

    ASTIA_CHECK(value.table == route_table_main);

    astia::net::clear_routes();
}

ASTIA_TEST(route_duplicate_identity_updates_in_place) {
    astia::net::clear_routes();

    const astia::u8 destination[4] = {10, 0, 0, 0};
    astia::u8       first_gw[4]    = {192, 168, 0, 1};
    astia::u8       second_gw[4]   = {192, 168, 0, 2};

    ASTIA_CHECK(astia::net::add_route(ipv4_route(destination, 8, first_gw, 1)));
    ASTIA_CHECK(astia::net::add_route(ipv4_route(destination, 8, second_gw, 1)));

    ASTIA_CHECK(astia::net::route_count() == 1);

    const astia::u8 probe[4] = {10, 1, 2, 3};

    auto chosen = astia::net::lookup_route(address_family::inet, view(probe, 4));

    ASTIA_CHECK(chosen.has_value);
    ASTIA_CHECK(std::memcmp(chosen.value.gateway.bytes, second_gw, 4) == 0);

    astia::net::clear_routes();
}

ASTIA_TEST(route_equal_prefix_prefers_lowest_index) {
    astia::net::clear_routes();

    const astia::u8 destination[4] = {172, 16, 0, 0};
    const astia::u8 probe[4]       = {172, 16, 1, 1};
    astia::u8       gw[4]          = {192, 168, 0, 1};

    ASTIA_CHECK(astia::net::add_route(ipv4_route(destination, 12, gw, 7)));
    ASTIA_CHECK(astia::net::add_route(ipv4_route(destination, 12, gw, 3)));

    auto chosen = astia::net::lookup_route(address_family::inet, view(probe, 4));

    ASTIA_CHECK(chosen.has_value);
    ASTIA_CHECK(chosen.value.index == 3);

    astia::net::clear_routes();
}

ASTIA_TEST(route_capacity_is_enforced_and_reusable) {
    astia::net::clear_routes();

    for (astia::u32 i = 0; i < astia::net::route_capacity; ++i) {
        const astia::u8 destination[4] = {10, static_cast<astia::u8>(i / 256),
                                          static_cast<astia::u8>(i % 256), 0};

        ASTIA_CHECK(astia::net::add_route(ipv4_route(destination, 24, nullptr, 1)));
    }

    ASTIA_CHECK(astia::net::route_count() == astia::net::route_capacity);

    const astia::u8 overflow[4] = {10, 99, 0, 0};

    ASTIA_CHECK(!astia::net::add_route(ipv4_route(overflow, 24, nullptr, 1)));

    route value{};

    ASTIA_CHECK(!astia::net::route_at(astia::net::route_capacity, value));

    ASTIA_CHECK(astia::net::remove_route(ipv4_route(overflow, 24, nullptr, 1)) == false);

    const astia::u8 first[4] = {10, 0, 0, 0};

    ASTIA_CHECK(astia::net::remove_route(ipv4_route(first, 24, nullptr, 1)));
    ASTIA_CHECK(astia::net::add_route(ipv4_route(overflow, 24, nullptr, 1)));
    ASTIA_CHECK(astia::net::route_count() == astia::net::route_capacity);

    astia::net::clear_routes();
}

ASTIA_TEST(route_validation_rejects_hostile_input) {
    astia::net::clear_routes();

    const astia::u8 destination[4] = {10, 0, 0, 0};
    astia::u8       gateway[4]     = {10, 0, 0, 1};

    route value = ipv4_route(destination, 8, nullptr, 1);

    value.destination = {};

    ASTIA_CHECK(!astia::net::add_route(value));

    value.destination =
        astia::net::address::from_address(address_family::inet, destination, 3);

    ASTIA_CHECK(!astia::net::add_route(value));

    value = ipv4_route(destination, 33, nullptr, 1);

    ASTIA_CHECK(!astia::net::add_route(value));

    value         = ipv4_route(destination, 8, gateway, 1);
    value.gateway = astia::net::address::from_address(address_family::inet6, gateway, 4);

    ASTIA_CHECK(!astia::net::add_route(value));

    value       = ipv4_route(destination, 8, nullptr, 1);
    value.table = 0;

    ASTIA_CHECK(!astia::net::add_route(value));

    value.table = astia::net::route_table_local;

    ASTIA_CHECK(astia::net::add_route(value));

    value.table = astia::net::route_table_local + 1;

    ASTIA_CHECK(!astia::net::add_route(value));

    value = ipv4_route(destination, 8, nullptr, 0);

    ASTIA_CHECK(!astia::net::add_route(value));

    value.flags = astia::net::route_reject;

    ASTIA_CHECK(astia::net::add_route(value));

    astia::net::clear_routes();
}

ASTIA_TEST(route_lookup_rejects_short_destination) {
    astia::net::clear_routes();

    const astia::u8 destination[4] = {10, 0, 0, 0};

    ASTIA_CHECK(astia::net::add_route(ipv4_route(destination, 0, nullptr, 1)));

    const astia::u8 short_view[3] = {10, 0, 0};

    ASTIA_CHECK(
        !astia::net::lookup_route(address_family::inet, view(short_view, 3)).has_value);

    astia::net::clear_routes();
}

ASTIA_TEST(route_concurrent_inserts_lose_nothing) {
    astia::net::clear_routes();

    constexpr astia::u32 thread_count = 4;
    constexpr astia::u32 per_thread   = astia::net::route_capacity / thread_count;

    std::atomic<astia::u32> rejected{0};

    std::thread workers[thread_count];

    for (astia::u32 worker = 0; worker < thread_count; ++worker) {
        workers[worker] = std::thread([worker, &rejected] {
            for (astia::u32 i = 0; i < per_thread; ++i) {
                const astia::u8 destination[4] = {10, static_cast<astia::u8>(worker),
                                                  static_cast<astia::u8>(i), 0};

                const route value = ipv4_route(destination, 24, nullptr, worker + 1);

                if (!astia::net::add_route(value))
                    rejected.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    for (std::thread& worker : workers) {
        worker.join();
    }

    ASTIA_CHECK(rejected.load(std::memory_order_relaxed) == 0);
    ASTIA_CHECK(astia::net::route_count() == thread_count * per_thread);

    astia::net::clear_routes();
}

static_assert(sizeof(astia_nl_route) == 68, "route wire layout changed");
static_assert(sizeof(astia_nl_address) == 60, "address wire layout changed");
