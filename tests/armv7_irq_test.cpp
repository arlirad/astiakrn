// Host test for the ARMv7 IRQ dispatch rules:
//   - a masked line runs nothing at all (no enter, no leave, no handler),
//   - enter refusing to run suppresses leave too,
//   - unregistering is refused while a dispatch is in flight, while the
//     depth guard is held, or while the line is unmasked,
//   - listeners run in registration order after the line handler.

#include <astia/arch/interrupts.hpp>

#include "irq_dispatch.hpp"
#include "pci_intx.hpp"
#include "test.hpp"

// The host test has no GIC: the controller half of mask/unmask is verified on
// QEMU, the line-table contract is what runs here.
namespace astia::arch::armv7 {
    u32  pci_line_enable_calls  = 0;
    u32  pci_line_disable_calls = 0;
    bool pci_line_enabled       = false;

    bool set_pci_intx_line_enabled(u8, bool enabled) {
        if (enabled) {
            ++pci_line_enable_calls;

            pci_line_enabled = true;
        }
        else {
            ++pci_line_disable_calls;

            pci_line_enabled = false;
        }

        return true;
    }
} // namespace astia::arch::armv7

// The interrupt guard around the line lock asks the CPU for its IRQ state.
// Provide it here so the test support library's generic IRQ stubs (which would
// collide with the real ARMv7 line table) are not pulled in.
namespace astia::arch::cpu {
    bool check_interrupts() {
        return true;
    }

    void nointerrupts() {}

    void interrupts() {}
} // namespace astia::arch::cpu

namespace {
    using namespace astia;

    u8       current_line = 0;
    unsigned handler_calls;
    unsigned enter_calls;
    unsigned leave_calls;
    bool     enter_result      = true;
    bool     unregister_inside = true;

    char order[8]{};
    u32  order_count = 0;

    void record(char value) {
        if (order_count < sizeof order)
            order[order_count++] = value;
    }

    void handler() {
        ++handler_calls;
        record('h');

        // A dispatch is in flight (and the depth guard is held), so the
        // teardown entry point must refuse.
        unregister_inside = arch::unregister_irq_handler(current_line);
    }

    bool enter(void*) {
        ++enter_calls;

        return enter_result;
    }

    void leave(void*) {
        ++leave_calls;
    }

    void first_listener(void*) {
        record('1');
    }

    void second_listener(void*) {
        record('2');
    }

    arch::irq_callback first{&first_listener, nullptr, nullptr};
    arch::irq_callback second{&second_listener, nullptr, nullptr};

    u8   mask_from_callback_line   = 0;
    bool mask_from_callback_result = false;

    void masking_listener(void*) {
        mask_from_callback_result = arch::mask_irq_handler(mask_from_callback_line);
    }

    arch::irq_callback masking{&masking_listener, nullptr, nullptr};

    void reset(u8 line) {
        current_line      = line;
        handler_calls     = 0;
        enter_calls       = 0;
        leave_calls       = 0;
        enter_result      = true;
        unregister_inside = true;
        order_count       = 0;
    }
} // namespace

ASTIA_TEST(armv7_irq_masked_line_runs_nothing) {
    constexpr u8 line = 64;

    reset(line);

    ASTIA_CHECK(arch::register_irq_handler(line, handler, enter, leave, nullptr));
    ASTIA_CHECK(arch::mask_irq_handler(line));

    ASTIA_CHECK(!arch::dispatch_irq_handler(line));
    ASTIA_CHECK(handler_calls == 0);
    ASTIA_CHECK(enter_calls == 0);
    ASTIA_CHECK(leave_calls == 0);

    ASTIA_CHECK(arch::unmask_irq_handler(line));
    ASTIA_CHECK(arch::dispatch_irq_handler(line));

    ASTIA_CHECK(handler_calls == 1);
    ASTIA_CHECK(enter_calls == 1);
    ASTIA_CHECK(leave_calls == 1);
    ASTIA_CHECK(unregister_inside == false);

    // The contract: unregister only after masking.
    ASTIA_CHECK(!arch::unregister_irq_handler(line));
    ASTIA_CHECK(arch::mask_irq_handler(line));
    ASTIA_CHECK(arch::unregister_irq_handler(line));
}

ASTIA_TEST(armv7_irq_refused_enter_skips_leave_and_handler) {
    constexpr u8 line = 65;

    reset(line);

    enter_result = false;

    ASTIA_CHECK(arch::register_irq_handler(line, handler, enter, leave, nullptr));
    ASTIA_CHECK(arch::unmask_irq_handler(line));
    ASTIA_CHECK(!arch::dispatch_irq_handler(line));

    ASTIA_CHECK(handler_calls == 0);
    ASTIA_CHECK(enter_calls == 1);
    ASTIA_CHECK(leave_calls == 0);

    ASTIA_CHECK(arch::mask_irq_handler(line));
    ASTIA_CHECK(arch::unregister_irq_handler(line));
}

ASTIA_TEST(armv7_irq_unregister_callback_needs_mask) {
    constexpr u8 line = 66;

    ASTIA_CHECK(arch::register_irq_callback(line, first));
    ASTIA_CHECK(arch::unmask_irq_handler(line));
    ASTIA_CHECK(!arch::unregister_irq_callback(line, first));
    ASTIA_CHECK(arch::mask_irq_handler(line));
    ASTIA_CHECK(arch::unregister_irq_callback(line, first));
}

ASTIA_TEST(armv7_irq_dispatch_runs_handler_then_listeners_in_order) {
    constexpr u8 line = 67;

    reset(line);

    ASTIA_CHECK(arch::register_irq_handler(line, handler, nullptr, nullptr, nullptr));
    ASTIA_CHECK(arch::register_irq_callback(line, first));
    ASTIA_CHECK(arch::register_irq_callback(line, second));
    ASTIA_CHECK(arch::unmask_irq_handler(line));
    ASTIA_CHECK(arch::dispatch_irq_handler(line));

    ASTIA_CHECK(handler_calls == 1);
    ASTIA_CHECK(order_count == 3);
    ASTIA_CHECK(order[0] == 'h' && order[1] == '1' && order[2] == '2');

    ASTIA_CHECK(arch::mask_irq_handler(line));
    ASTIA_CHECK(arch::unregister_irq_callback(line, first));
    ASTIA_CHECK(arch::unregister_irq_callback(line, second));
    ASTIA_CHECK(arch::unregister_irq_handler(line));
}

ASTIA_TEST(armv7_irq_mask_from_callback_does_not_deadlock) {
    constexpr u8 line = 70;

    mask_from_callback_line   = line;
    mask_from_callback_result = false;

    ASTIA_CHECK(arch::register_irq_callback(line, masking));
    ASTIA_CHECK(arch::unmask_irq_handler(line));
    ASTIA_CHECK(arch::dispatch_irq_handler(line));

    ASTIA_CHECK(mask_from_callback_result);

    // The dispatch dropped the line lock before the callback, so the line is
    // now masked and its callback can be unlinked.
    ASTIA_CHECK(arch::unregister_irq_callback(line, masking));
}

ASTIA_TEST(armv7_irq_unregister_handler_keeps_foreign_callbacks) {
    constexpr u8 line = 69;

    reset(line);

    ASTIA_CHECK(arch::register_irq_handler(line, handler, nullptr, nullptr, nullptr));
    ASTIA_CHECK(arch::register_irq_callback(line, first));
    ASTIA_CHECK(arch::mask_irq_handler(line));

    // The handler entry is not the callback list owner: refusing keeps the
    // foreign callback linked instead of orphaning it.
    ASTIA_CHECK(!arch::unregister_irq_handler(line));
    ASTIA_CHECK(arch::unregister_irq_callback(line, first));
    ASTIA_CHECK(arch::unregister_irq_handler(line));
}

ASTIA_TEST(armv7_irq_masks_nest_and_drive_the_controller_once) {
    constexpr u8 line = 71;

    astia::arch::armv7::pci_line_enable_calls  = 0;
    astia::arch::armv7::pci_line_disable_calls = 0;

    ASTIA_CHECK(arch::register_irq_callback(line, first));

    ASTIA_CHECK(arch::mask_irq_handler(line));
    ASTIA_CHECK(arch::mask_irq_handler(line));
    ASTIA_CHECK(astia::arch::armv7::pci_line_disable_calls == 1);

    // One unmask leaves the second mask in place.
    ASTIA_CHECK(arch::unmask_irq_handler(line));
    ASTIA_CHECK(astia::arch::armv7::pci_line_enable_calls == 0);
    ASTIA_CHECK(!arch::dispatch_irq_handler(line));

    // The last unmask reopens the controller and dispatch.
    ASTIA_CHECK(arch::unmask_irq_handler(line));
    ASTIA_CHECK(astia::arch::armv7::pci_line_enable_calls == 1);
    ASTIA_CHECK(arch::dispatch_irq_handler(line));

    ASTIA_CHECK(arch::mask_irq_handler(line));
    ASTIA_CHECK(arch::unregister_irq_callback(line, first));
}

ASTIA_TEST(armv7_irq_outer_service_depth_refuses_teardown) {
    constexpr u8 line = 68;

    reset(line);

    ASTIA_CHECK(arch::register_irq_handler(line, handler, nullptr, nullptr, nullptr));
    ASTIA_CHECK(arch::register_irq_callback(line, first));
    ASTIA_CHECK(arch::mask_irq_handler(line));

    // The boot IRQ entry holds the depth across acknowledge..EOI.
    arch::enter_irq_dispatch();
    ASTIA_CHECK(!arch::unregister_irq_callback(line, first));
    ASTIA_CHECK(!arch::unregister_irq_handler(line));
    arch::leave_irq_dispatch();

    ASTIA_CHECK(arch::unregister_irq_callback(line, first));
    ASTIA_CHECK(arch::unregister_irq_handler(line));
}
