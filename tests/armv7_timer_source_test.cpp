#include "../src/arch/armv7/timer.hpp"
#include "support/test.hpp"

// The ARMv7 platform timer keeps one process-wide install slot, so a single
// test drives its whole lifecycle in order: empty, published, refused second
// install.
namespace {
    using namespace astia;

    u64 test_counter(void*) {
        return 42;
    }

    void test_arm(void*, u64) {}
} // namespace

ASTIA_TEST(armv7_timer_source_installs_once_and_never_exposes_a_partial_slot) {
    // Before any install the defensive accessor hands out a zeroed descriptor
    // rather than the raw slot.
    const arch::timers::timer_source& empty = arch::armv7::timer::source();

    ASTIA_CHECK(empty.frequency_hz == 0);
    ASTIA_CHECK(empty.counter == nullptr);
    ASTIA_CHECK(empty.arm == nullptr);
    ASTIA_CHECK(!arch::armv7::timer::available());
    ASTIA_CHECK(arch::armv7::timer::count() == 0);
    ASTIA_CHECK(arch::armv7::timer::frequency() == 0);
    ASTIA_CHECK(!arch::armv7::timer::arm(1));

    arch::timers::timer_source source{};

    source.frequency_hz       = 1'000'000;
    source.max_interval_ticks = 100;
    source.counter            = test_counter;
    source.arm                = test_arm;

    // An invalid descriptor is rejected without consuming the install.
    ASTIA_CHECK(!arch::armv7::timer::install_source(arch::timers::timer_source{}));
    ASTIA_CHECK(!arch::armv7::timer::available());

    ASTIA_CHECK(arch::armv7::timer::install_source(source));
    ASTIA_CHECK(arch::armv7::timer::available());
    ASTIA_CHECK(arch::armv7::timer::frequency() == 1'000'000);
    ASTIA_CHECK(arch::armv7::timer::count() == 42);
    ASTIA_CHECK(arch::armv7::timer::arm(50));

    const arch::timers::timer_source& installed = arch::armv7::timer::source();

    ASTIA_CHECK(installed.frequency_hz == source.frequency_hz);
    ASTIA_CHECK(installed.counter == source.counter);
    ASTIA_CHECK(installed.arm == source.arm);

    arch::timers::timer_source second = source;

    second.frequency_hz = 2'000'000;

    ASTIA_CHECK(!arch::armv7::timer::install_source(second));
    ASTIA_CHECK(arch::armv7::timer::source().frequency_hz == 1'000'000);
}
