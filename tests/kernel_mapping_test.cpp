#include <astia/mm/kernel_mapping.hpp>

#include "test.hpp"

ASTIA_TEST(kernel_mapping_reserve_rejects_zero_and_overflow) {
    astia::mm::kernel_mapping mapping;
    const astia::u64          too_many = (~astia::u64{0}) / astia::mm::page_size + 1;

    ASTIA_CHECK(!mapping.reserve(0));
    ASTIA_CHECK(!mapping.reserve(static_cast<astia::usz>(too_many)));
    ASTIA_CHECK(!mapping.valid());
    ASTIA_CHECK(mapping.reserve(1));
    ASTIA_CHECK(mapping.pages() == 1);
    ASTIA_CHECK(mapping.valid());
}
