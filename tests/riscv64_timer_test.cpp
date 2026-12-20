#include "../src/arch/riscv64/timer.hpp"
#include "support/test.hpp"

// The RISC-V64 timer has one comparator register. A later core timer must not
// postpone an earlier pending scheduler tick.
namespace {
    using astia::arch::riscv64::timer::next_comparator_deadline;

    ASTIA_TEST(riscv64_timer_keeps_the_earliest_pending_deadline) {
        ASTIA_CHECK(next_comparator_deadline(0, 100, 200) == 200);

        ASTIA_CHECK(next_comparator_deadline(150, 100, 200) == 150);
        ASTIA_CHECK(next_comparator_deadline(150, 100, 1000) == 150);

        ASTIA_CHECK(next_comparator_deadline(150, 100, 120) == 120);
        ASTIA_CHECK(next_comparator_deadline(150, 100, 150) == 150);

        // arm_next_event preserves an expired pending comparator until its
        // interrupt is dispatched, so an unrelated later timer cannot clear it.
    }
} // namespace
