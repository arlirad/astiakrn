#include "test.hpp"
#include "timer.hpp"

namespace {
    using namespace astia;
    namespace timer = astia::plat::sparc_sun4m::timer;
} // namespace

ASTIA_TEST(sparc_timer_limit_conversion) {
    ASTIA_CHECK(timer::limit_for_milliseconds(0) == 0);
    // 1 ms is 2000 counter periods, each advancing the counter by 512.
    ASTIA_CHECK(timer::limit_for_milliseconds(1) == 0x000fa000);
    // The stage's 10 ms interrupt interval.
    ASTIA_CHECK(timer::limit_for_milliseconds(10) == 0x009c4000);
    ASTIA_CHECK(timer::limit_for_milliseconds(5) < timer::limit_for_milliseconds(10));
}

ASTIA_TEST(sparc_timer_limit_saturates) {
    // The 31-bit limit holds 22 bits of periods; longer intervals clamp to
    // the largest representable value instead of wrapping.
    constexpr u32 maximum = 0x7ffffe00;

    ASTIA_CHECK(timer::limit_for_milliseconds(2097) == 0x7ffda000);
    ASTIA_CHECK(timer::limit_for_milliseconds(2098) == maximum);
    ASTIA_CHECK(timer::limit_for_milliseconds(0xffffffffu) == maximum);
}

ASTIA_TEST(sparc_timer_period_conversion) {
    // One period is 500 ns; a deadline rounds up so it never fires early.
    ASTIA_CHECK(timer::periods_for_nanoseconds(0) == 0);
    ASTIA_CHECK(timer::periods_for_nanoseconds(1) == 1);
    ASTIA_CHECK(timer::periods_for_nanoseconds(500) == 1);
    ASTIA_CHECK(timer::periods_for_nanoseconds(501) == 2);
    ASTIA_CHECK(timer::periods_for_nanoseconds(1000000) == 2000);
    ASTIA_CHECK(timer::periods_for_nanoseconds(~u64{0}) ==
                ~u64{0} / timer::timer_period_ns + 1);

    ASTIA_CHECK(timer::limit_for_periods(0) == 0);
    ASTIA_CHECK(timer::limit_for_periods(1) == 0x200);
    ASTIA_CHECK(timer::limit_for_periods(timer::max_periods) == 0x7ffffe00);
    ASTIA_CHECK(timer::limit_for_periods(timer::max_periods + 1) == 0x7ffffe00);
}
