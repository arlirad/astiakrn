// Host test for the i686 IRQ dispatch rules:
//   - a masked line runs nothing at all (no enter, no leave, no handler),
//   - enter refusing to run suppresses leave too,
//   - unregistering is refused while a dispatch is in flight, while the
//     depth guard is held, or while the line is unmasked.
#include <astia/arch/interrupts.hpp>
#include <astia/arch/x86/pic.hpp>

#include "interrupts.hpp"
#include "test.hpp"

// The PIT tick is hardware: the dispatch under test only reaches it for
// IRQ0, which these tests do not use.
namespace astia::arch::i686 {
    void timer_tick(bool) {}
} // namespace astia::arch::i686

// The PIC is hardware: record calls instead of touching the ports.
namespace astia::arch::x86::pic {
    void remap() {}

    void mask(u8) {}

    void unmask(u8) {}

    void eoi(u32) {}
} // namespace astia::arch::x86::pic

namespace {
    using namespace astia;

    constexpr u8  test_line   = 1;
    constexpr u32 test_vector = arch::i686::interrupts::irq_vector_base + test_line;

    unsigned handler_calls;
    unsigned enter_calls;
    unsigned leave_calls;
    bool     enter_result      = true;
    bool     unregister_inside = true;

    void handler() {
        ++handler_calls;

        // A dispatch is in flight (and the depth guard is held), so the
        // teardown entry point must refuse.
        unregister_inside = arch::unregister_irq_handler(test_line);
    }

    bool enter(void*) {
        ++enter_calls;

        return enter_result;
    }

    void leave(void*) {
        ++leave_calls;
    }

    void callback_handler(void*) {
        ++handler_calls;
    }

    void reset() {
        handler_calls     = 0;
        enter_calls       = 0;
        leave_calls       = 0;
        enter_result      = true;
        unregister_inside = true;
    }
} // namespace

ASTIA_TEST(i686_irq_masked_line_runs_nothing) {
    reset();

    ASTIA_CHECK(arch::register_irq_handler(test_line, handler, enter, leave, nullptr));
    ASTIA_CHECK(arch::mask_irq_handler(test_line));

    arch::i686::interrupts::service_irq(test_vector);

    ASTIA_CHECK(handler_calls == 0);
    ASTIA_CHECK(enter_calls == 0);
    ASTIA_CHECK(leave_calls == 0);

    ASTIA_CHECK(arch::unmask_irq_handler(test_line));

    arch::i686::interrupts::service_irq(test_vector);

    ASTIA_CHECK(handler_calls == 1);
    ASTIA_CHECK(enter_calls == 1);
    ASTIA_CHECK(leave_calls == 1);
    ASTIA_CHECK(unregister_inside == false);

    // The contract: unregister only after masking.
    ASTIA_CHECK(!arch::unregister_irq_handler(test_line));
    ASTIA_CHECK(arch::mask_irq_handler(test_line));
    ASTIA_CHECK(arch::unregister_irq_handler(test_line));
}

ASTIA_TEST(i686_irq_refused_enter_skips_leave_and_handler) {
    reset();

    enter_result = false;

    ASTIA_CHECK(arch::register_irq_handler(test_line, handler, enter, leave, nullptr));
    ASTIA_CHECK(arch::unmask_irq_handler(test_line));

    arch::i686::interrupts::service_irq(test_vector);

    ASTIA_CHECK(handler_calls == 0);
    ASTIA_CHECK(enter_calls == 1);
    ASTIA_CHECK(leave_calls == 0);
    ASTIA_CHECK(arch::mask_irq_handler(test_line));
    ASTIA_CHECK(arch::unregister_irq_handler(test_line));
}

ASTIA_TEST(i686_irq_unregister_callback_needs_mask) {
    static arch::irq_callback callback{};

    callback.handler = callback_handler;

    ASTIA_CHECK(arch::register_irq_callback(test_line, callback));
    ASTIA_CHECK(arch::unmask_irq_handler(test_line));
    ASTIA_CHECK(!arch::unregister_irq_callback(test_line, callback));
    ASTIA_CHECK(arch::mask_irq_handler(test_line));
    ASTIA_CHECK(arch::unregister_irq_callback(test_line, callback));
}
