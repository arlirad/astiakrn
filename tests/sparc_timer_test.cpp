#include "test.hpp"
#include "timer.hpp"

namespace {
    using namespace astia;
    namespace timer = astia::plat::sparc_virt::timer;
} // namespace

ASTIA_TEST(sparc_timer_limit_conversion) {
    ASTIA_CHECK(timer::limit_for_milliseconds(0) == 0);
    // 1 ms is 2000 counter periods, each advancing the counter by 512.
    ASTIA_CHECK(timer::limit_for_milliseconds(1) == 0x000fa000);
    // The stage's 10 ms interrupt interval.
    ASTIA_CHECK(timer::limit_for_milliseconds(10) == 0x009c4000);
    ASTIA_CHECK(timer::limit_for_milliseconds(5) <
                timer::limit_for_milliseconds(10));
}

ASTIA_TEST(sparc_timer_limit_saturates) {
    // The 31-bit limit holds 22 bits of periods; longer intervals clamp to
    // the largest representable value instead of wrapping.
    constexpr u32 maximum = 0x7ffffe00;

    ASTIA_CHECK(timer::limit_for_milliseconds(2097) == 0x7ffda000);
    ASTIA_CHECK(timer::limit_for_milliseconds(2098) == maximum);
    ASTIA_CHECK(timer::limit_for_milliseconds(0xffffffffu) == maximum);
}
