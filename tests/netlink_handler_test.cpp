#include <astia/core/handler.hpp>
#include <astia/net/netlink.hpp>
#include <astia/net/netlink_abi.hpp>

#include "support/test.hpp"

namespace {
    struct mock_domain {
        using id_type    = astia::u16;
        using entry_type = int (*)(int);

        static constexpr astia::usz capacity = 4;
        static constexpr bool       complete = false;

        static constexpr astia::usz slot(id_type value) {
            return value;
        }

        static constexpr bool valid_id(id_type value) {
            return value != 0;
        }

        static constexpr bool valid_entry(const entry_type& value) {
            return value != nullptr;
        }
    };

    struct complete_domain {
        using id_type    = astia::u16;
        using entry_type = int (*)(int);

        static constexpr astia::usz capacity = 3;
        static constexpr bool       complete = true;

        static constexpr astia::usz slot(id_type value) {
            return value;
        }

        static constexpr bool valid_id(id_type value) {
            return value < capacity;
        }

        static constexpr bool valid_entry(const entry_type& value) {
            return value != nullptr;
        }
    };

    int double_value(int value) {
        return value * 2;
    }

    int triple_value(int value) {
        return value * 3;
    }

    using mock_descriptor = astia::core::handler_descriptor<mock_domain>;

    astia::core::handler_registry<mock_domain, 4> mock_registry;

    bool install_mock(const void* descriptor, astia::core::owner_id owner) {
        return mock_registry.install(*static_cast<const mock_descriptor*>(descriptor),
                                     owner);
    }

    astia::usz count_mock(astia::core::owner_id owner) {
        return mock_registry.count_owner(owner);
    }

    void uninstall_mock(astia::core::owner_id owner) {
        (void) mock_registry.uninstall_owner(owner);
    }

    astia::core::handler_domain mock_domain_entry{0x4D4B, "mock", &install_mock,
                                                  &count_mock, &uninstall_mock};

    struct dump_rows
        : astia::net::handler<dump_rows, 0x1234, astia::net::message_kind::dump> {
        static astia::i32 fill(astia::usz index, astia::span<astia::u8> payload) {
            if (index >= payload.size())
                return 0;

            payload[index] = static_cast<astia::u8>(index + 1);

            return 1;
        }
    };

    struct selector_rows
        : astia::net::handler<selector_rows, 0x1236, astia::net::message_kind::dump> {
        static astia::i32 fill(astia::usz index, astia::span<const astia::u8> request,
                               astia::span<astia::u8> payload) {
            if (index != 0 || request.empty() || payload.empty())
                return 0;

            payload[0] = request[0];

            return 1;
        }
    };

    struct set_value
        : astia::net::handler<set_value, 0x1235, astia::net::message_kind::request> {
        static astia::i32 mutate(astia::span<const astia::u8> body) {
            return body.empty() ? -1 : static_cast<astia::i32>(body[0]);
        }
    };

    struct push_event
        : astia::net::handler<push_event, 0x1236, astia::net::message_kind::event, 3> {
        static astia::usz event(const void* value, astia::span<astia::u8> payload) {
            if (value == nullptr || payload.empty())
                return 0;

            payload[0] = *static_cast<const astia::u8*>(value);

            return 1;
        }
    };

    struct oversized_group : astia::net::handler<oversized_group, 0x1237,
                                                 astia::net::message_kind::event, 32> {
        static astia::usz event(const void*, astia::span<astia::u8>) {
            return 0;
        }
    };
} // namespace

ASTIA_TEST(handler_registry_installs_and_finds) {
    astia::core::handler_registry<mock_domain, 4> registry;

    ASTIA_CHECK(registry.count() == 0);
    ASTIA_CHECK(!registry.find(1));

    ASTIA_CHECK(registry.install({1, &double_value}));
    ASTIA_CHECK(registry.install({2, &triple_value}, 7));
    ASTIA_CHECK(registry.count() == 2);

    const auto found = registry.find(2);

    ASTIA_CHECK(found);
    ASTIA_CHECK(found.value->entry(5) == 15);
    ASTIA_CHECK(found.owner == 7);
    ASTIA_CHECK(registry.find(1).owner == astia::core::kernel_owner);
}

ASTIA_TEST(handler_registry_refuses_duplicates_and_invalid_entries) {
    astia::core::handler_registry<mock_domain, 2> registry;

    ASTIA_CHECK(!registry.install({0, &double_value}));
    ASTIA_CHECK(!registry.install({1, nullptr}));
    ASTIA_CHECK(registry.install({1, &double_value}));
    ASTIA_CHECK(!registry.install({1, &triple_value}));
    ASTIA_CHECK(registry.install({2, &triple_value}));
    ASTIA_CHECK(!registry.install({3, &double_value}));
    ASTIA_CHECK(registry.count() == 2);
}

ASTIA_TEST(handler_registry_uninstalls_by_id_and_owner) {
    astia::core::handler_registry<mock_domain, 4> registry;

    ASTIA_CHECK(registry.install({1, &double_value}, 7));
    ASTIA_CHECK(registry.install({2, &triple_value}, 7));
    ASTIA_CHECK(registry.install({3, &double_value}, 8));
    ASTIA_CHECK(registry.count_owner(7) == 2);
    ASTIA_CHECK(registry.uninstall_owner(7) == 2);
    ASTIA_CHECK(registry.count_owner(7) == 0);
    ASTIA_CHECK(registry.count() == 1);
    ASTIA_CHECK(registry.uninstall(3));
    ASTIA_CHECK(!registry.uninstall(3));
    ASTIA_CHECK(!registry.find(1));
}

ASTIA_TEST(handler_table_installs_by_slot) {
    astia::core::handler_table<mock_domain> table;

    ASTIA_CHECK(!table.ready());
    ASTIA_CHECK(table.install({1, &double_value}));
    ASTIA_CHECK(!table.install({1, &triple_value}));
    ASTIA_CHECK(!table.install({0, &double_value}));
    ASTIA_CHECK(!table.install({5, &double_value}));

    ASTIA_CHECK(table.find(1)->entry(4) == 8);
    ASTIA_CHECK(table.find(2) == nullptr);

    table.seal();

    ASTIA_CHECK(table.ready());
    table.clear();
    ASTIA_CHECK(!table.ready());
    ASTIA_CHECK(table.find(1) == nullptr);
}

ASTIA_TEST(handler_table_requires_a_complete_manifest) {
    const astia::core::handler_descriptor<complete_domain> entries[] = {
        {0, &double_value}, {1, &triple_value}, {2, &double_value}};

    astia::core::handler_table<complete_domain> table;

    ASTIA_CHECK(table.build(entries, 3));
    ASTIA_CHECK(table.ready());
    ASTIA_CHECK(table.size() == 3);
    ASTIA_CHECK(table.find(1)->entry(3) == 9);

    const astia::core::handler_descriptor<complete_domain> incomplete[] = {
        {0, &double_value}};

    astia::core::handler_table<complete_domain> second;

    ASTIA_CHECK(!second.build(incomplete, 1));
    ASTIA_CHECK(!second.ready());
    ASTIA_CHECK(second.find(0) == nullptr);

    astia::core::handler_descriptor<complete_domain> duplicate[] = {
        {0, &double_value}, {0, &triple_value}, {2, &double_value}};

    astia::core::handler_table<complete_domain> third;

    ASTIA_CHECK(!third.build(duplicate, 3));
    ASTIA_CHECK(third.size() == 0);
}

ASTIA_TEST(handler_manifest_validates_ids_and_entries) {
    const mock_descriptor good[] = {{1, &double_value}, {2, &triple_value}};

    ASTIA_CHECK(astia::core::valid_manifest(good, 2));

    const mock_descriptor duplicate[] = {{1, &double_value}, {1, &triple_value}};

    ASTIA_CHECK(!astia::core::valid_manifest(duplicate, 2));

    const mock_descriptor zero[] = {{0, &double_value}};

    ASTIA_CHECK(!astia::core::valid_manifest(zero, 1));

    const mock_descriptor empty[] = {{1, nullptr}};

    ASTIA_CHECK(!astia::core::valid_manifest(empty, 1));
    ASTIA_CHECK(astia::core::valid_manifest<mock_domain>(nullptr, 0));
}

ASTIA_TEST(handler_domain_registry_dispatches_to_its_domain) {
    ASTIA_CHECK(astia::core::register_handler_domain(mock_domain_entry));
    ASTIA_CHECK(!astia::core::register_handler_domain(mock_domain_entry));

    const mock_descriptor descriptor{1, &double_value};

    ASTIA_CHECK(astia::core::install_handler(mock_domain_entry.tag, &descriptor, 7));
    ASTIA_CHECK(!astia::core::install_handler(0xFFFF, &descriptor, 7));
    ASTIA_CHECK(astia::core::handlers_owned_by(7) == 1);
    ASTIA_CHECK(astia::core::uninstall_handlers(7));
    ASTIA_CHECK(astia::core::handlers_owned_by(7) == 0);

    astia::core::unregister_handler_domain(mock_domain_entry);
    ASTIA_CHECK(!astia::core::install_handler(mock_domain_entry.tag, &descriptor, 7));
}

ASTIA_TEST(netlink_dump_handler_publishes_only_fill) {
    static_assert(dump_rows::descriptor.id == 0x1234);
    static_assert(dump_rows::descriptor.entry.kind == astia::net::message_kind::dump);
    static_assert(astia::net::netlink_domain::valid_entry(dump_rows::descriptor.entry));

    ASTIA_CHECK(astia::net::netlink_domain::valid_id(dump_rows::descriptor.id));

    astia::u8 payload[4]{};

    ASTIA_CHECK(dump_rows::descriptor.entry.fill(
                    1, astia::span<const astia::u8>(),
                    astia::span<astia::u8>(payload, sizeof payload)) == 1);
    ASTIA_CHECK(payload[1] == 2);
}

ASTIA_TEST(netlink_dump_handler_receives_request_body) {
    astia::u8       payload[1]{};
    const astia::u8 request[] = {0x2a};

    ASTIA_CHECK(selector_rows::descriptor.entry.fill(
                    0, astia::span<const astia::u8>(request, sizeof request),
                    astia::span<astia::u8>(payload, sizeof payload)) == 1);
    ASTIA_CHECK(payload[0] == 0x2a);
}

ASTIA_TEST(netlink_request_handler_publishes_only_mutate) {
    static_assert(set_value::descriptor.entry.kind == astia::net::message_kind::request);
    static_assert(astia::net::netlink_domain::valid_entry(set_value::descriptor.entry));

    const astia::u8 body[] = {7};

    ASTIA_CHECK(set_value::descriptor.entry.mutate(
                    astia::span<const astia::u8>(body, sizeof body)) == 7);
}

ASTIA_TEST(netlink_event_handler_publishes_only_event) {
    static_assert(push_event::descriptor.entry.kind == astia::net::message_kind::event);
    static_assert(astia::net::netlink_domain::valid_entry(push_event::descriptor.entry));

    const astia::u8 value = 9;
    astia::u8       payload[1]{};

    ASTIA_CHECK(push_event::descriptor.entry.event(
                    &value, astia::span<astia::u8>(payload, sizeof payload)) == 1);
    ASTIA_CHECK(payload[0] == 9);
}

ASTIA_TEST(netlink_bind_address_decodes_groups) {
    astia_sockaddr address{};

    address.family = static_cast<astia::u32>(astia::net::address_family::netlink);

    astia::u32 groups = 1;

    ASTIA_CHECK(astia::net::netlink_groups(address, groups));
    ASTIA_CHECK(groups == 0);

    astia_sockaddr_nl value{};

    value.nl_family = static_cast<unsigned short>(astia::net::address_family::netlink);
    value.nl_groups = 0x5;

    // libc carries the sockaddr payload without the family pair.
    __builtin_memcpy(address.data, reinterpret_cast<const astia::u8*>(&value) + 2,
                     sizeof value - 2);

    address.len = sizeof value;

    ASTIA_CHECK(astia::net::netlink_groups(address, groups));
    ASTIA_CHECK(groups == 0x5);

    address.len = sizeof value - 1;

    ASTIA_CHECK(!astia::net::netlink_groups(address, groups));

    address.family = 1;

    ASTIA_CHECK(!astia::net::netlink_groups(address, groups));
}
