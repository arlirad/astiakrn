#include <astia/input/event.hpp>
#include <astia/input/key.hpp>

#include "ps2_fake_8042.hpp"
#include "ps2_keyboard.hpp"
#include "support/test.hpp"
#include <initializer_list>

using astia::dev::io_port_window;
using astia::input::event_sink;
using astia::input::key;
using astia::input::key_event;
using astia::ps2::ps2_controller;
using astia::ps2::ps2_error;
using astia::ps2::ps2_keyboard;

namespace {
    struct capture_sink {
        static constexpr astia::u32 capacity = 64;

        key_event  events[capacity]{};
        astia::u32 length = 0;
        bool       accept = true;
        astia::u32 calls  = 0;

        static bool put(void* context, key_event event) {
            auto& self = *static_cast<capture_sink*>(context);

            ++self.calls;

            if (!self.accept)
                return false;

            if (self.length < capacity)
                self.events[self.length++] = event;

            return true;
        }
    };

    event_sink sink_for(capture_sink& capture) {
        return {&capture, capture_sink::put};
    }

    void feed_text(ps2_keyboard& keyboard, std::initializer_list<astia::u8> bytes) {
        for (astia::u8 byte : bytes) {
            ASTIA_CHECK(keyboard.feed(byte));
        }
    }
} // namespace

ASTIA_TEST(keyboard_press_and_release_events) {
    astia::test::fake_8042 fake;
    astia::dev::pio_bus    bus = astia::test::fake_ps2_bus(fake);
    io_port_window         window{bus, 0x60, 0x64};
    ps2_controller         controller(window, 64);
    capture_sink           capture;
    ps2_keyboard           keyboard(controller, sink_for(capture));

    feed_text(keyboard, {0x1C});
    ASTIA_CHECK(capture.length == 1);
    ASTIA_CHECK(capture.events[0].code == key::a);
    ASTIA_CHECK(capture.events[0].pressed);

    feed_text(keyboard, {0xF0, 0x1C});
    ASTIA_CHECK(capture.length == 2);
    ASTIA_CHECK(capture.events[1].code == key::a);
    ASTIA_CHECK(!capture.events[1].pressed);

    // Transport typematic make codes are forwarded as repeated presses; the
    // input core, not the driver, owns repeat timing.
    feed_text(keyboard, {0x1C, 0x1C});
    ASTIA_CHECK(capture.length == 4);
    ASTIA_CHECK(capture.events[2].code == key::a && capture.events[2].pressed);
    ASTIA_CHECK(capture.events[3].code == key::a && capture.events[3].pressed);
}

ASTIA_TEST(keyboard_modifier_and_lock_events) {
    astia::test::fake_8042 fake;
    astia::dev::pio_bus    bus = astia::test::fake_ps2_bus(fake);
    io_port_window         window{bus, 0x60, 0x64};
    ps2_controller         controller(window, 64);
    capture_sink           capture;
    ps2_keyboard           keyboard(controller, sink_for(capture));

    feed_text(keyboard, {0x12});
    ASTIA_CHECK(capture.length == 1 && capture.events[0].code == key::left_shift &&
                capture.events[0].pressed);

    feed_text(keyboard, {0xF0, 0x12});
    ASTIA_CHECK(capture.length == 2 && !capture.events[1].pressed);

    feed_text(keyboard, {0x58, 0x58, 0xF0, 0x58});
    ASTIA_CHECK(capture.length == 5);
    ASTIA_CHECK(capture.events[2].code == key::caps_lock && capture.events[2].pressed);
    ASTIA_CHECK(capture.events[3].code == key::caps_lock && capture.events[3].pressed);
    ASTIA_CHECK(capture.events[4].code == key::caps_lock && !capture.events[4].pressed);
}

ASTIA_TEST(keyboard_arrows_function_keys_and_keypad) {
    astia::test::fake_8042 fake;
    astia::dev::pio_bus    bus = astia::test::fake_ps2_bus(fake);
    io_port_window         window{bus, 0x60, 0x64};
    ps2_controller         controller(window, 64);
    capture_sink           capture;
    ps2_keyboard           keyboard(controller, sink_for(capture));

    feed_text(keyboard, {0xE0, 0x75, 0xE0, 0x72, 0xE0, 0x74, 0xE0, 0x6B});
    ASTIA_CHECK(capture.length == 4);
    ASTIA_CHECK(capture.events[0].code == key::up);
    ASTIA_CHECK(capture.events[1].code == key::down);
    ASTIA_CHECK(capture.events[2].code == key::right);
    ASTIA_CHECK(capture.events[3].code == key::left);

    feed_text(keyboard, {0x05, 0x03, 0x66, 0x5A});
    ASTIA_CHECK(capture.length == 8);
    ASTIA_CHECK(capture.events[4].code == key::f1);
    ASTIA_CHECK(capture.events[5].code == key::f5);
    ASTIA_CHECK(capture.events[6].code == key::backspace);
    ASTIA_CHECK(capture.events[7].code == key::enter);

    feed_text(keyboard, {0x69, 0xE0, 0x1C, 0xE0, 0x4A});
    ASTIA_CHECK(capture.length == 11);
    ASTIA_CHECK(capture.events[8].code == key::keypad_1);
    ASTIA_CHECK(capture.events[9].code == key::keypad_enter);
    ASTIA_CHECK(capture.events[10].code == key::keypad_divide);
}

ASTIA_TEST(keyboard_irq_drain_is_bounded) {
    astia::test::fake_8042 fake;

    for (astia::u32 i = 0; i < 100; ++i) {
        fake.queue_keyboard(0x1C);
    }

    astia::dev::pio_bus bus = astia::test::fake_ps2_bus(fake);
    io_port_window      window{bus, 0x60, 0x64};
    ps2_controller      controller(window, 64);
    capture_sink        capture;
    ps2_keyboard        keyboard(controller, sink_for(capture));

    keyboard.irq();
    ASTIA_CHECK(capture.calls == 64);
    keyboard.irq();
    ASTIA_CHECK(capture.calls == 100);
    keyboard.irq();
    ASTIA_CHECK(capture.calls == 100);
}

ASTIA_TEST(keyboard_initialize_resets_selects_set2_and_scans) {
    astia::test::fake_8042 fake;
    astia::dev::pio_bus    bus = astia::test::fake_ps2_bus(fake);
    io_port_window         window{bus, 0x60, 0x64};
    ps2_controller         controller(window, 64);
    capture_sink           capture;
    ps2_keyboard           keyboard(controller, sink_for(capture));

    ASTIA_CHECK(keyboard.initialize() == ps2_error::none);
    ASTIA_CHECK(fake.keyboard_commands.size() == 4);
    ASTIA_CHECK(fake.keyboard_commands[0] == 0xFF);
    ASTIA_CHECK(fake.keyboard_commands[1] == 0xF0);
    ASTIA_CHECK(fake.keyboard_commands[2] == 0x02);
    ASTIA_CHECK(fake.keyboard_commands[3] == 0xF4);
}

ASTIA_TEST(keyboard_sink_failure_propagates) {
    astia::test::fake_8042 fake;
    astia::dev::pio_bus    bus = astia::test::fake_ps2_bus(fake);
    io_port_window         window{bus, 0x60, 0x64};
    ps2_controller         controller(window, 64);
    capture_sink           capture;

    capture.accept = false;

    ps2_keyboard keyboard(controller, sink_for(capture));

    ASTIA_CHECK(!keyboard.feed(0x1C));

    capture.accept = true;

    ASTIA_CHECK(keyboard.feed(0xF0));
    ASTIA_CHECK(keyboard.feed(0x1C));
    ASTIA_CHECK(capture.length == 1);
    ASTIA_CHECK(capture.events[0].code == key::a);
    ASTIA_CHECK(!capture.events[0].pressed);
}
