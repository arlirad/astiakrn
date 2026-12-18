// Host test for the ARMv7 line table: dispatch runs the line handler and then
// every listener in registration order, a masked line keeps its claim but is
// skipped, and teardown is refused while a dispatch (including the whole
// acknowledge..EOI service) is in flight.

#include <astia/arch/interrupts.hpp>

#include "irq_dispatch.hpp"
#include "test.hpp"

namespace {
    using namespace astia;

    constexpr u8 in_flight_line = 65;

    char order[8]{};
    u32  order_count = 0;

    void record(char value) {
        if (order_count < sizeof order)
            order[order_count++] = value;
    }

    void line_handler() {
        record('h');
    }

    void first_listener(void*) {
        record('1');
    }

    void second_listener(void*) {
        record('2');
    }

    arch::irq_callback first{&first_listener, nullptr, nullptr};
    arch::irq_callback second{&second_listener, nullptr, nullptr};

    bool callback_unregister_refused = false;
    bool handler_unregister_refused  = false;

    void refusing_handler() {
        record('r');

        callback_unregister_refused =
            !arch::unregister_irq_callback(in_flight_line, first);
        handler_unregister_refused = !arch::unregister_irq_handler(in_flight_line);
    }
} // namespace

ASTIA_TEST(armv7_irq_dispatch_runs_handler_then_listeners_in_order) {
    constexpr u8 line = 64;

    order_count = 0;

    ASTIA_CHECK(arch::register_irq_handler(line, line_handler));
    ASTIA_CHECK(arch::register_irq_callback(line, first));
    ASTIA_CHECK(arch::register_irq_callback(line, second));
    ASTIA_CHECK(arch::dispatch_irq_handler(line));

    ASTIA_CHECK(order_count == 3);
    ASTIA_CHECK(order[0] == 'h' && order[1] == '1' && order[2] == '2');

    ASTIA_CHECK(arch::unregister_irq_callback(line, first));
    ASTIA_CHECK(arch::unregister_irq_callback(line, second));
    ASTIA_CHECK(arch::unregister_irq_handler(line));
}

ASTIA_TEST(armv7_irq_masked_line_keeps_claim_and_skips_dispatch) {
    constexpr u8 line = 66;

    order_count = 0;

    ASTIA_CHECK(arch::register_irq_handler(line, line_handler));
    ASTIA_CHECK(arch::register_irq_callback(line, first));

    ASTIA_CHECK(arch::mask_irq_handler(line));
    ASTIA_CHECK(!arch::dispatch_irq_handler(line));
    ASTIA_CHECK(order_count == 0);

    ASTIA_CHECK(arch::unmask_irq_handler(line));
    ASTIA_CHECK(arch::dispatch_irq_handler(line));
    ASTIA_CHECK(order_count == 2);

    ASTIA_CHECK(arch::unregister_irq_callback(line, first));
    ASTIA_CHECK(arch::unregister_irq_handler(line));
}

ASTIA_TEST(armv7_irq_teardown_refused_during_dispatch) {
    callback_unregister_refused = false;
    handler_unregister_refused  = false;

    ASTIA_CHECK(arch::register_irq_handler(in_flight_line, refusing_handler));
    ASTIA_CHECK(arch::register_irq_callback(in_flight_line, first));

    ASTIA_CHECK(arch::dispatch_irq_handler(in_flight_line));
    ASTIA_CHECK(callback_unregister_refused);
    ASTIA_CHECK(handler_unregister_refused);

    // Once the dispatch drained, the same teardown succeeds.
    ASTIA_CHECK(arch::unregister_irq_callback(in_flight_line, first));
    ASTIA_CHECK(arch::unregister_irq_handler(in_flight_line));
}

ASTIA_TEST(armv7_irq_outer_service_depth_refuses_teardown) {
    constexpr u8 line = 67;

    ASTIA_CHECK(arch::register_irq_handler(line, line_handler));
    ASTIA_CHECK(arch::register_irq_callback(line, first));

    // The boot IRQ entry holds the depth across acknowledge..EOI.
    arch::enter_irq_dispatch();
    ASTIA_CHECK(!arch::unregister_irq_callback(line, first));
    ASTIA_CHECK(!arch::unregister_irq_handler(line));
    arch::leave_irq_dispatch();

    ASTIA_CHECK(arch::unregister_irq_callback(line, first));
    ASTIA_CHECK(arch::unregister_irq_handler(line));
}
