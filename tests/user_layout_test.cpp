#include <astia/proc/user_layout.hpp>

#include "test.hpp"

using astia::proc::is_user_address_canonical;
using astia::proc::is_user_address_range;
using astia::proc::user_address_limit;
using astia::proc::user_image_base;
using astia::proc::user_tls_mapping_max;
using astia::proc::tls_slot_range;

ASTIA_TEST(user_layout_canonical_addresses) {
    ASTIA_CHECK(is_user_address_canonical(0));
    ASTIA_CHECK(is_user_address_canonical(user_address_limit - 1));
    ASTIA_CHECK(is_user_address_canonical(0xffff800000000000ull));
    ASTIA_CHECK(is_user_address_canonical(0xffffffffffffffffull));
    ASTIA_CHECK(!is_user_address_canonical(0x0000800000000000ull));
    ASTIA_CHECK(!is_user_address_canonical(0x0001000000000000ull));
    ASTIA_CHECK(!is_user_address_canonical(0xffff000000000000ull));
}

ASTIA_TEST(user_layout_user_address_ranges) {
    ASTIA_CHECK(is_user_address_range(user_image_base, astia::mm::page_size));
    ASTIA_CHECK(is_user_address_range(user_address_limit - 1));
    ASTIA_CHECK(!is_user_address_range(user_address_limit));
    ASTIA_CHECK(!is_user_address_range(user_address_limit - 1, 2));
    ASTIA_CHECK(!is_user_address_range(0x0001000000000000ull));
    ASTIA_CHECK(!is_user_address_range(~astia::u64{}, 2));
    ASTIA_CHECK(!is_user_address_range(user_image_base, 0));
    // The user window starts at image_base: a free address below it (the
    // kernel's own half on unified-address-space ports) is not a user range.
    ASTIA_CHECK(!is_user_address_range(user_image_base - 1));
    ASTIA_CHECK(!is_user_address_range(user_image_base - 1, astia::mm::page_size));
    ASTIA_CHECK(!is_user_address_range(0));
}

ASTIA_TEST(user_layout_tls_slots_use_derived_capacity) {
    astia::u64 base = 0;

    ASTIA_CHECK(tls_slot_range(4096, user_tls_mapping_max, base));
    ASTIA_CHECK(base >= astia::proc::user_tls_arena_floor);
    ASTIA_CHECK(base + user_tls_mapping_max <= astia::proc::user_tls_arena_top);
    ASTIA_CHECK(!tls_slot_range(~astia::u32{}, user_tls_mapping_max, base));
}

ASTIA_TEST(user_layout_exec_rejects_reserved_tls_and_ring_ranges) {
    ASTIA_CHECK(astia::proc::user_range_overlaps_executable_reserved(
        astia::proc::user_tls_arena_floor, astia::mm::page_size));
    ASTIA_CHECK(astia::proc::user_range_overlaps_executable_reserved(
        astia::proc::user_ring_base, astia::mm::page_size));
    ASTIA_CHECK(!astia::proc::user_range_overlaps_executable_reserved(
        user_image_base, astia::mm::page_size));
}
