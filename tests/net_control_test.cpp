#include <astia/di/context.hpp>
#include <astia/net/control.hpp>
#include <astia/net/link.hpp>
#include <astia/net/registry.hpp>
#include <astia/net/route.hpp>

#include "support/address_helper_host.hpp"
#include "support/test.hpp"

#include <coroutine>
#include <cstring>

namespace astia::core {
    bool schedule_resume(std::coroutine_handle<>, astia::u64) {
        return false;
    }

    void cancel_resume(std::coroutine_handle<>, astia::u64) {}
} // namespace astia::core

namespace {
    struct fake_link final : astia::net::link {
        astia::net::address mac{};

        astia::net::link_kind kind() const override {
            return astia::net::link_kind::ethernet;
        }

        astia::net::hardware_type hardware() const override {
            return astia::net::hardware_type::ethernet;
        }

        const astia::net::address& local_address() const override {
            return mac;
        }

        astia::core::task<void> send(const astia::net::address&, astia::net::protocol_id,
                                     astia::span<const astia::u8>,
                                     astia::core::cltoken) override {
            co_return astia::error_t::enone;
        }

        void rx(astia::net::packet_view) override {}
    };
} // namespace

ASTIA_TEST(net_control_names_and_snapshots) {
    fake_link link;

    astia::net::netdev first{"rtl8139", nullptr};

    first.set_name("eth0");
    first.set_kind(astia::net::link_kind::ethernet);

    ASTIA_CHECK(
        astia::di::current().resolve<astia::net::registry>()->register_device(first));
    ASTIA_CHECK(std::strcmp(first.name(), "eth0") == 0);
    ASTIA_CHECK(first.attach(astia::mm::shptr<astia::net::link>::borrowed(&link)));

    const astia::u8 address[] = {10, 0, 2, 15};

    ASTIA_CHECK(astia::net::set_address(
                    first, astia::net::protocol_id::ipv4,
                    astia::span<const astia::u8>(address, sizeof address), 24) == 0);
    ASTIA_CHECK(astia::net::has_address(first, astia::net::protocol_id::ipv4));

    astia::net::interface_snapshot links[4]{};
    astia::net::address_snapshot   addresses[8]{};

    ASTIA_CHECK(astia::net::interface_count() == 1);
    ASTIA_CHECK(astia::net::snapshot_interfaces(
                    astia::span<astia::net::interface_snapshot>(links, 4)) == 1);
    ASTIA_CHECK(std::strcmp(links[0].name, "eth0") == 0);
    ASTIA_CHECK(links[0].index == 1);

    ASTIA_CHECK(astia::net::address_count() == 1);
    ASTIA_CHECK(astia::net::snapshot_addresses(
                    astia::span<astia::net::address_snapshot>(addresses, 8)) == 1);
    ASTIA_CHECK(addresses[0].protocol == astia::net::protocol_id::ipv4);
    ASTIA_CHECK(addresses[0].prefix == 24);
    ASTIA_CHECK(addresses[0].length == 4);
    ASTIA_CHECK(addresses[0].bytes[0] == 10 && addresses[0].bytes[3] == 15);

    ASTIA_CHECK(astia::net::set_prefix(first, astia::net::protocol_id::ipv4, 16) == 0);
    ASTIA_CHECK(link.address_at(0)->prefix == 16);

    ASTIA_CHECK(astia::net::set_admin_up(first, false) == 0);
    ASTIA_CHECK((first.link_flags() & astia::net::link_admin_up) == 0);
    ASTIA_CHECK(astia::net::set_admin_up(first, true) == 0);
    ASTIA_CHECK((first.link_flags() & astia::net::link_admin_up) != 0);

    ASTIA_CHECK(astia::net::set_mtu(first, 9000) == 0);
    ASTIA_CHECK(static_cast<astia::u16>(first.mtu()) == 9000);

    ASTIA_CHECK(astia::net::clear_address(
                    first, astia::net::protocol_id::ipv4,
                    astia::span<const astia::u8>(address, sizeof address)) == 0);
    ASTIA_CHECK(!astia::net::has_address(first, astia::net::protocol_id::ipv4));

    ASTIA_CHECK(
        astia::di::current().resolve<astia::net::registry>()->unregister_device(first));
    ASTIA_CHECK(astia::net::interface_count() == 0);
    ASTIA_CHECK(astia::net::address_count() == 0);
}

ASTIA_TEST(route_select_uses_the_gateway_for_off_link_traffic) {
    astia::net::clear_routes();

    fake_link link;

    const astia::u8 mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};

    link.mac = astia::net::address::from_packet(mac, sizeof mac);

    astia::net::netdev device{"routing", nullptr};

    device.set_name("eth-r");
    device.set_kind(astia::net::link_kind::ethernet);

    ASTIA_CHECK(
        astia::di::current().resolve<astia::net::registry>()->register_device(device));
    ASTIA_CHECK(device.attach(astia::mm::shptr<astia::net::link>::borrowed(&link)));

    const astia::u8 local_bytes[4] = {192, 168, 0, 77};

    ASTIA_CHECK(link.assign_address(
        astia::net::protocol_id::ipv4,
        astia::span<const astia::u8>(local_bytes, sizeof local_bytes), 24));

    const astia::u32 index =
        astia::di::current().resolve<astia::net::registry>()->index_of(device);

    ASTIA_CHECK(index != 0);

    const astia::u8 gateway_bytes[4] = {192, 168, 0, 1};

    const astia::u8 any_bytes[4] = {0, 0, 0, 0};

    astia::net::route table{};

    table.index              = index;
    table.destination_length = 0;
    table.destination        = astia::net::address::from_address(
        astia::net::address_family::inet, any_bytes, sizeof any_bytes);
    table.gateway = astia::net::address::from_address(
        astia::net::address_family::inet, gateway_bytes, sizeof gateway_bytes);

    ASTIA_CHECK(table.gateway.valid());
    ASTIA_CHECK(astia::net::add_route(table));

    const astia::u8 remote_bytes[4] = {8, 8, 8, 8};

    const auto decision = astia::net::select_route(astia::net::address::from_address(
        astia::net::address_family::inet, remote_bytes, sizeof remote_bytes));

    ASTIA_CHECK(decision.has_value);
    ASTIA_CHECK(astia::net::resolve_link(decision.value.egress).get() == &link);
    ASTIA_CHECK(decision.value.next_hop == table.gateway);
    ASTIA_CHECK(decision.value.source ==
                astia::net::address::from_address(astia::net::address_family::inet,
                                                  local_bytes, sizeof local_bytes));

    astia::net::clear_routes();
    ASTIA_CHECK(
        astia::di::current().resolve<astia::net::registry>()->unregister_device(device));
}

ASTIA_TEST(route_select_falls_back_to_the_first_link_without_routes) {
    astia::net::clear_routes();

    fake_link link;

    astia::net::netdev device{"routing", nullptr};

    device.set_name("eth-f");
    device.set_kind(astia::net::link_kind::ethernet);

    ASTIA_CHECK(
        astia::di::current().resolve<astia::net::registry>()->register_device(device));
    ASTIA_CHECK(device.attach(astia::mm::shptr<astia::net::link>::borrowed(&link)));

    const astia::u8 local_bytes[4] = {10, 0, 2, 15};

    ASTIA_CHECK(link.assign_address(
        astia::net::protocol_id::ipv4,
        astia::span<const astia::u8>(local_bytes, sizeof local_bytes), 24));

    const astia::u8 peer_bytes[4] = {10, 0, 2, 2};
    const auto peer = astia::net::address::from_address(astia::net::address_family::inet,
                                                        peer_bytes, sizeof peer_bytes);

    const auto decision = astia::net::select_route(peer);

    ASTIA_CHECK(decision.has_value);
    ASTIA_CHECK(astia::net::resolve_link(decision.value.egress).get() == &link);
    ASTIA_CHECK(decision.value.next_hop == peer);
    ASTIA_CHECK(decision.value.source ==
                astia::net::address::from_address(astia::net::address_family::inet,
                                                  local_bytes, sizeof local_bytes));

    ASTIA_CHECK(
        astia::di::current().resolve<astia::net::registry>()->unregister_device(device));
}

ASTIA_TEST(route_select_reports_reject_routes) {
    astia::net::clear_routes();

    fake_link link;

    astia::net::netdev device{"routing", nullptr};

    device.set_name("eth-x");
    device.set_kind(astia::net::link_kind::ethernet);

    ASTIA_CHECK(
        astia::di::current().resolve<astia::net::registry>()->register_device(device));
    ASTIA_CHECK(device.attach(astia::mm::shptr<astia::net::link>::borrowed(&link)));

    const astia::u8 any_bytes[4] = {0, 0, 0, 0};

    astia::net::route blocked{};

    blocked.index =
        astia::di::current().resolve<astia::net::registry>()->index_of(device);
    blocked.destination_length = 0;
    blocked.destination        = astia::net::address::from_address(
        astia::net::address_family::inet, any_bytes, sizeof any_bytes);
    blocked.flags = astia::net::route_reject;

    ASTIA_CHECK(astia::net::add_route(blocked));

    const astia::u8 remote_bytes[4] = {203, 0, 113, 9};
    const auto      decision = astia::net::select_route(astia::net::address::from_address(
        astia::net::address_family::inet, remote_bytes, sizeof remote_bytes));

    ASTIA_CHECK(decision.has_value);
    ASTIA_CHECK(decision.value.reject);
    ASTIA_CHECK(!decision.value.egress);

    astia::net::clear_routes();
    ASTIA_CHECK(
        astia::di::current().resolve<astia::net::registry>()->unregister_device(device));
}
