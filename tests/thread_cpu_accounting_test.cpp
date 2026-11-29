// CPU ticks are charged per thread and summed across a process's thread
// table.  The isolation case pins the property times() depends on: a second
// table's counters never appear in the first table's total.

#include <astia/arch/context.hpp>
#include <astia/mm/heap.hpp>

#include "support/test.hpp"
#include "thread.hpp"

namespace astia::arch {
    struct context {};

    context* context_create() {
        return nullptr;
    }

    void context_destroy(context*) {}
} // namespace astia::arch

namespace astia::mm::heap {
    void free(void*) {}
} // namespace astia::mm::heap

ASTIA_TEST(cpu_ticks_charge_user_and_system_separately) {
    astia::proc::thread value(nullptr, 1);

    ASTIA_CHECK(value.user_ticks() == 0);
    ASTIA_CHECK(value.system_ticks() == 0);

    value.charge_cpu_tick(true);
    value.charge_cpu_tick(true);
    value.charge_cpu_tick(false);

    ASTIA_CHECK(value.user_ticks() == 2);
    ASTIA_CHECK(value.system_ticks() == 1);
}

ASTIA_TEST(cpu_usage_sums_a_thread_table_and_skips_empty_slots) {
    astia::proc::thread first(nullptr, 1);
    astia::proc::thread second(nullptr, 2);
    astia::proc::thread third(nullptr, 3);

    first.charge_cpu_tick(true);
    first.charge_cpu_tick(true);
    first.charge_cpu_tick(true);
    first.charge_cpu_tick(false);

    second.charge_cpu_tick(true);
    second.charge_cpu_tick(false);
    second.charge_cpu_tick(false);

    third.charge_cpu_tick(false);

    astia::proc::thread* table[4] = {&first, nullptr, &second, &third};

    const astia::proc::cpu_usage total = astia::proc::sum_cpu_usage(table, 4);

    ASTIA_CHECK(total.user_ticks == 4);
    ASTIA_CHECK(total.system_ticks == 4);
}

ASTIA_TEST(cpu_usage_does_not_leak_between_thread_tables) {
    astia::proc::thread first(nullptr, 1);
    astia::proc::thread second(nullptr, 2);

    first.charge_cpu_tick(true);
    second.charge_cpu_tick(false);
    second.charge_cpu_tick(false);

    astia::proc::thread* first_table[1]  = {&first};
    astia::proc::thread* second_table[1] = {&second};

    const astia::proc::cpu_usage first_total = astia::proc::sum_cpu_usage(first_table, 1);
    const astia::proc::cpu_usage second_total =
        astia::proc::sum_cpu_usage(second_table, 1);

    ASTIA_CHECK(first_total.user_ticks == 1);
    ASTIA_CHECK(first_total.system_ticks == 0);
    ASTIA_CHECK(second_total.user_ticks == 0);
    ASTIA_CHECK(second_total.system_ticks == 2);
}

ASTIA_TEST(cpu_usage_of_an_empty_table_is_zero) {
    const astia::proc::cpu_usage total = astia::proc::sum_cpu_usage(nullptr, 8);

    ASTIA_CHECK(total.user_ticks == 0);
    ASTIA_CHECK(total.system_ticks == 0);
}
