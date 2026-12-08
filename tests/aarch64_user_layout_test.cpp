#include <astia/arch/aarch64/user_layout.hpp>

#include "support/test.hpp"

namespace {
    using namespace astia;
    using policy = arch::aarch64::user_layout_policy;

    ASTIA_TEST(aarch64_user_layout_matches_the_shared_window) {
        ASTIA_CHECK(policy::virtual_address_bits == 48);
        ASTIA_CHECK(policy::image_base == 0x0000000040000000ULL);
        ASTIA_CHECK(policy::address_limit == (u64{1} << 47));
        ASTIA_CHECK(policy::image_base < policy::mmap_top);
        ASTIA_CHECK(policy::mmap_top < policy::address_limit);
        ASTIA_CHECK(policy::stack_top < policy::address_limit);
        ASTIA_CHECK(policy::tls_base < policy::address_limit);
        ASTIA_CHECK(policy::process_tls_first < policy::tls_base);
        ASTIA_CHECK(policy::ring_base % policy::ring_slot_span == 0);
        ASTIA_CHECK(policy::ring_base + policy::ring_slot_span <= policy::address_limit);
    }

    ASTIA_TEST(aarch64_user_layout_canonical_addresses) {
        ASTIA_CHECK(policy::is_canonical(0));
        ASTIA_CHECK(policy::is_canonical(policy::address_limit - 1));
        ASTIA_CHECK(policy::is_canonical(0xffff800000000000ULL));
        ASTIA_CHECK(policy::is_canonical(0xffffffffffffffffULL));
        ASTIA_CHECK(!policy::is_canonical(0x0000800000000000ULL));
        ASTIA_CHECK(!policy::is_canonical(0x0001000000000000ULL));
        ASTIA_CHECK(!policy::is_canonical(0xffff000000000000ULL));
    }
} // namespace
