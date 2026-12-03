#include <astia/bit.hpp>

#include "test.hpp"

ASTIA_TEST(bit_popcount_edges) {
    ASTIA_CHECK(astia::bit::popcount(0) == 0);
    ASTIA_CHECK(astia::bit::popcount(1) == 1);
    ASTIA_CHECK(astia::bit::popcount(~astia::u64{0}) == 64);
    ASTIA_CHECK(astia::bit::popcount(0x8000'0000'0000'0001ull) == 2);
    ASTIA_CHECK(astia::bit::popcount(0xffff'ffff'ffff'ffffull) == 64);
}

ASTIA_TEST(bit_popcount_matches_reference) {
    for (astia::u32 value = 0; value < 256; ++value) {
        astia::u32 expected = 0;

        for (astia::u32 bits = value; bits != 0; bits >>= 1) {
            expected += bits & 1;
        }

        ASTIA_CHECK(astia::bit::popcount(value) == expected);
    }
}

ASTIA_TEST(bit_countr_zero_edges) {
    ASTIA_CHECK(astia::bit::countr_zero(0) == 64);
    ASTIA_CHECK(astia::bit::countr_zero(1) == 0);
    ASTIA_CHECK(astia::bit::countr_zero(2) == 1);
    ASTIA_CHECK(astia::bit::countr_zero(1ull << 63) == 63);
}

ASTIA_TEST(bit_countl_zero_edges) {
    ASTIA_CHECK(astia::bit::countl_zero(0) == 64);
    ASTIA_CHECK(astia::bit::countl_zero(1) == 63);
    ASTIA_CHECK(astia::bit::countl_zero(2) == 62);
    ASTIA_CHECK(astia::bit::countl_zero(1ull << 63) == 0);
}
