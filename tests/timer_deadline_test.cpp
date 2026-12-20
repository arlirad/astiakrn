#include <astia/arch/timer_deadline.hpp>

#include "support/test.hpp"

namespace {
    using astia::arch::timer_detail::comparator_deadline;

    ASTIA_TEST(timer_deadline_keeps_earliest_and_preserves_expired_interrupt) {
        comparator_deadline timer;

        auto decision = timer.arm(100, 200);

        ASTIA_CHECK(decision.program);
        ASTIA_CHECK(decision.deadline == 200);

        decision = timer.arm(110, 1000);

        ASTIA_CHECK(decision.program);
        ASTIA_CHECK(decision.deadline == 200);

        decision = timer.arm(120, 150);

        ASTIA_CHECK(decision.program);
        ASTIA_CHECK(decision.deadline == 150);

        // Do not clear a timer interrupt that has expired but has not yet
        // dispatched; only an earlier deadline may replace it.
        decision = timer.arm(150, 300);

        ASTIA_CHECK(!decision.program);
        ASTIA_CHECK(decision.deadline == 150);
        ASTIA_CHECK(timer.pending() == 150);

        decision = timer.arm(150, 140);

        ASTIA_CHECK(decision.program);
        ASTIA_CHECK(decision.deadline == 140);

        timer.fired();
        ASTIA_CHECK(timer.pending() == 0);

        decision = timer.arm(200, 250);

        ASTIA_CHECK(decision.program);
        ASTIA_CHECK(decision.deadline == 250);

        comparator_deadline hart0;
        comparator_deadline hart1;

        ASTIA_CHECK(hart0.arm(100, 200).program);
        ASTIA_CHECK(hart1.arm(100, 300).program);
        ASTIA_CHECK(hart0.pending() == 200);
        ASTIA_CHECK(hart1.pending() == 300);

        hart0.fired();
        ASTIA_CHECK(hart0.pending() == 0);
        ASTIA_CHECK(hart1.pending() == 300);
    }
} // namespace
