#include <astia/net/control.hpp>
#include <astia/net/ioctl.hpp>
#include <astia/net/link.hpp>
#include <astia/net/registry.hpp>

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
        astia::net::link_address mac{};

        astia::net::link_kind kind() const override {
            return astia::net::link_kind::ethernet;
        }

        astia::net::hardware_type hardware() const override {
            return astia::net::hardware_type::ethernet;
        }

        const astia::net::link_address& local_address() const override {
            return mac;
        }

        astia::core::task<void> send(const astia::net::link_address&,
                                     astia::net::protocol_id,
                                     astia::span<const astia::u8>,
                                     astia::core::cltoken) override {
            co_return astia::error_t::enone;
        }

        void rx(astia::net::packet_view) override {}
    };

    void write_sockaddr(astia::u8* storage, const astia::u8 (&bytes)[4]) {
        __builtin_memset(storage, 0, 16);

        const astia::u16 family =
            static_cast<astia::u16>(astia::net::address_family::inet);

        __builtin_memcpy(storage, &family, sizeof family);
        __builtin_memcpy(storage + 4, bytes, 4);
    }

    void fill_name(astia_ifreq& request, const char* name) {
        __builtin_memset(&request, 0, sizeof request);

        astia::u32 index = 0;

        while (index < sizeof(request.name) - 1 && name[index] != '\0') {
            request.name[index] = name[index];

            ++index;
        }
    }
} // namespace

ASTIA_TEST(net_control_names_and_snapshots) {
    fake_link link;

    astia::net::netdev first{"rtl8139", nullptr};

    first.set_name("eth0");
    first.set_kind(astia::net::link_kind::ethernet);

    ASTIA_CHECK(astia::net::devices().register_device(first));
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

    ASTIA_CHECK(astia::net::devices().unregister_device(first));
    ASTIA_CHECK(astia::net::interface_count() == 0);
    ASTIA_CHECK(astia::net::address_count() == 0);
}

ASTIA_TEST(net_control_legacy_ioctl) {
    fake_link link;

    astia::net::netdev device{"legacy", nullptr};

    device.set_kind(astia::net::link_kind::ethernet);
    device.add_link_flags(astia::net::link_up);

    ASTIA_CHECK(astia::net::devices().register_device(device));
    ASTIA_CHECK(device.attach(astia::mm::shptr<astia::net::link>::borrowed(&link)));

    const astia::u8 address[] = {192, 168, 0, 77};
    const astia::u8 mask[]    = {255, 255, 255, 0};

    astia_ifreq request;

    fill_name(request, "legacy");

    write_sockaddr(request.value.address, address);
    ASTIA_CHECK(astia::net::legacy_ioctl(ASTIA_SIOCSIFADDR, request) == 0);

    write_sockaddr(request.value.netmask, mask);
    ASTIA_CHECK(astia::net::legacy_ioctl(ASTIA_SIOCSIFNETMASK, request) == 0);
    ASTIA_CHECK(link.address_at(0)->prefix == 24);

    fill_name(request, "legacy");
    ASTIA_CHECK(astia::net::legacy_ioctl(ASTIA_SIOCGIFFLAGS, request) == 0);
    ASTIA_CHECK((request.value.flags & ASTIA_IFF_UP) != 0);
    ASTIA_CHECK((request.value.flags & ASTIA_IFF_RUNNING) != 0);

    fill_name(request, "legacy");
    ASTIA_CHECK(astia::net::legacy_ioctl(ASTIA_SIOCGIFADDR, request) == 0);
    ASTIA_CHECK(request.value.address[4] == 192);
    ASTIA_CHECK(request.value.address[7] == 77);

    fill_name(request, "legacy");
    ASTIA_CHECK(astia::net::legacy_ioctl(ASTIA_SIOCGIFNETMASK, request) == 0);
    ASTIA_CHECK(request.value.netmask[4] == 255);
    ASTIA_CHECK(request.value.netmask[7] == 0);

    fill_name(request, "legacy");

    request.value.flags = 0;

    ASTIA_CHECK(astia::net::legacy_ioctl(ASTIA_SIOCSIFFLAGS, request) == 0);
    ASTIA_CHECK((device.link_flags() & astia::net::link_admin_up) == 0);

    fill_name(request, "legacy");

    request.value.mtu = 1400;

    ASTIA_CHECK(astia::net::legacy_ioctl(ASTIA_SIOCSIFMTU, request) == 0);
    ASTIA_CHECK(static_cast<astia::u16>(device.mtu()) == 1400);

    fill_name(request, "missing");
    ASTIA_CHECK(astia::net::legacy_ioctl(ASTIA_SIOCGIFFLAGS, request) == -ENODEV);

    ASTIA_CHECK(astia::net::devices().unregister_device(device));
}
