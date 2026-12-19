#include "../src/arch/riscv32/timer.hpp"
#include "support/test.hpp"

// The riscv32 timer has one comparator register.  A later arm used to
// postpone an earlier pending deadline (TCP delayed ACKs starving the
// periodic tick), so the selection is pinned here: the earliest future
// deadline always wins.
namespace {
    using astia::arch::riscv32::timer::next_comparator_deadline;

    ASTIA_TEST(riscv32_timer_keeps_the_earliest_pending_deadline) {
        // Nothing pending, or the pending deadline already expired: the new
        // deadline is programmed.
        ASTIA_CHECK(next_comparator_deadline(0, 100, 200) == 200);
        ASTIA_CHECK(next_comparator_deadline(50, 100, 200) == 200);

        // A pending deadline still in the future and earlier than the new
        // one is kept - this is the tick-starvation case.
        ASTIA_CHECK(next_comparator_deadline(150, 100, 200) == 150);
        ASTIA_CHECK(next_comparator_deadline(150, 100, 1000) == 150);

        // A new deadline that is earlier wins.
        ASTIA_CHECK(next_comparator_deadline(150, 100, 120) == 120);

        // Equal deadlines are unchanged.
        ASTIA_CHECK(next_comparator_deadline(150, 100, 150) == 150);
    }
} // namespace
