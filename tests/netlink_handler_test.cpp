#include <astia/core/handler.hpp>
#include <astia/net/netlink.hpp>

#include "support/test.hpp"

namespace {
    struct mock_domain {
        using id_type    = astia::u16;
        using entry_type = int (*)(int);

        static constexpr bool valid_id(id_type value) {
            return value != 0;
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

    struct dump_rows
        : astia::net::handler<dump_rows, 0x1234, astia::net::message_kind::dump> {
        static astia::i32 fill(astia::usz index, astia::span<astia::u8> payload) {
            if (index >= payload.size())
                return 0;

            payload[index] = static_cast<astia::u8>(index + 1);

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
        : astia::net::handler<push_event, 0x1236, astia::net::message_kind::event> {
        static astia::usz event(const void* value, astia::span<astia::u8> payload) {
            if (value == nullptr || payload.empty())
                return 0;

            payload[0] = *static_cast<const astia::u8*>(value);

            return 1;
        }
    };
} // namespace

ASTIA_TEST(handler_registry_installs_and_finds) {
    astia::core::handler_registry<mock_domain, 4> registry;

    ASTIA_CHECK(registry.count() == 0);
    ASTIA_CHECK(registry.find(1) == nullptr);

    ASTIA_CHECK(registry.install({1, &double_value}));
    ASTIA_CHECK(registry.install({2, &triple_value}));
    ASTIA_CHECK(registry.count() == 2);

    const auto* found = registry.find(2);

    ASTIA_CHECK(found != nullptr);
    ASTIA_CHECK(found->entry(5) == 15);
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

ASTIA_TEST(handler_registry_uninstalls) {
    astia::core::handler_registry<mock_domain, 2> registry;

    ASTIA_CHECK(registry.install({1, &double_value}));
    ASTIA_CHECK(registry.uninstall(1));
    ASTIA_CHECK(!registry.uninstall(1));
    ASTIA_CHECK(registry.find(1) == nullptr);
    ASTIA_CHECK(registry.install({1, &triple_value}));
    ASTIA_CHECK(registry.find(1)->entry(2) == 6);
}

ASTIA_TEST(handler_manifest_validates_ids_and_entries) {
    using descriptor = astia::core::handler_descriptor<mock_domain>;

    const descriptor good[] = {{1, &double_value}, {2, &triple_value}};

    ASTIA_CHECK(astia::core::valid_manifest(good, 2));

    const descriptor duplicate[] = {{1, &double_value}, {1, &triple_value}};

    ASTIA_CHECK(!astia::core::valid_manifest(duplicate, 2));

    const descriptor zero[] = {{0, &double_value}};

    ASTIA_CHECK(!astia::core::valid_manifest(zero, 1));

    const descriptor empty[] = {{1, nullptr}};

    ASTIA_CHECK(!astia::core::valid_manifest(empty, 1));
    ASTIA_CHECK(astia::core::valid_manifest<mock_domain>(nullptr, 0));
}

ASTIA_TEST(netlink_dump_handler_publishes_only_fill) {
    static_assert(dump_rows::descriptor.id == 0x1234);
    static_assert(dump_rows::descriptor.entry.kind == astia::net::message_kind::dump);
    static_assert(astia::net::netlink_domain::valid_entry(dump_rows::descriptor.entry));

    ASTIA_CHECK(astia::net::netlink_domain::valid_id(dump_rows::descriptor.id));

    astia::u8 payload[4]{};

    ASTIA_CHECK(dump_rows::descriptor.entry.fill(
                    1, astia::span<astia::u8>(payload, sizeof payload)) == 1);
    ASTIA_CHECK(payload[1] == 2);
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
