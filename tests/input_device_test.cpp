#include <astia/input/device.hpp>

#include "event_publisher.hpp"
#include "repeat.hpp"
#include "support/timer_host.hpp"
#include "test.hpp"

namespace {
    astia::u8  captured[256]{};
    astia::u32 captured_length = 0;

    void clear_capture() {
        captured_length = 0;
    }

    bool capture_equals(const char* text) {
        astia::u32 i = 0;

        for (; i < captured_length; ++i) {
            if (text[i] == '\0' || static_cast<char>(captured[i]) != text[i])
                return false;
        }

        return text[i] == '\0';
    }

    bool submit_key(astia::input::device_handle handle, astia::input::key code,
                    bool pressed) {
        return astia::input::submit(handle, {code, pressed});
    }

    void press_key(astia::input::device_handle handle, astia::input::key code) {
        ASTIA_CHECK(submit_key(handle, code, true));
    }

    void release_key(astia::input::device_handle handle, astia::input::key code) {
        ASTIA_CHECK(submit_key(handle, code, false));
    }

    struct published_event {
        astia::input::key       code;
        bool                    pressed;
        astia::input::modifiers modifiers;
    };

    published_event published[8]{};
    astia::u32      published_count = 0;

    void clear_published() {
        published_count = 0;
    }

    void capture_published(astia::input::key code, bool pressed,
                           const astia::input::modifiers& modifiers) {
        if (published_count < 8)
            published[published_count] = {code, pressed, modifiers};

        ++published_count;
    }

    astia::input::pointer_event published_pointer[8]{};
    astia::u32                  published_pointer_count = 0;

    void capture_pointer(astia::input::pointer_event event) {
        if (published_pointer_count < 8)
            published_pointer[published_pointer_count] = event;

        ++published_pointer_count;
    }
} // namespace

namespace astia::dev {
    astia::u32 switched_terminal = ~astia::u32{0};
    astia::u32 switch_count      = 0;

    astia::u32 tty_terminal_count() {
        return 4;
    }

    bool tty_switch_terminal(astia::u32 index) {
        switched_terminal = index;

        ++switch_count;

        return true;
    }

    bool tty_input_write(u8 byte) {
        if (captured_length < sizeof captured)
            captured[captured_length] = byte;

        ++captured_length;

        return true;
    }
} // namespace astia::dev

using astia::input::close_device;
using astia::input::device_handle;
using astia::input::key;
using astia::input::open_device;
using astia::input::reset_device;
using astia::input::submit;
using astia::input::typematic;

ASTIA_TEST(input_typematic_state_machine) {
    typematic repeat;

    ASTIA_CHECK(repeat.tick(0) == key::none);

    repeat.press(key::a, 1000);
    ASTIA_CHECK(repeat.armed);
    ASTIA_CHECK(repeat.tick(1000 + typematic::delay_ns - 1) == key::none);
    ASTIA_CHECK(repeat.tick(1000 + typematic::delay_ns) == key::a);
    ASTIA_CHECK(repeat.tick(1000 + typematic::delay_ns + typematic::period_ns - 1) ==
                key::none);
    ASTIA_CHECK(repeat.tick(1000 + typematic::delay_ns + typematic::period_ns) == key::a);

    repeat.press(key::b, 5000);
    repeat.release(key::a);
    ASTIA_CHECK(repeat.armed);
    ASTIA_CHECK(repeat.code == key::b);
    repeat.release(key::b);
    ASTIA_CHECK(!repeat.armed);
    ASTIA_CHECK(repeat.tick(10000) == key::none);
}

ASTIA_TEST(input_device_open_close_and_stale_handles) {
    astia::test::timer_reset();
    clear_capture();

    device_handle first = open_device();

    ASTIA_CHECK(first.valid());
    ASTIA_CHECK(submit_key(first, key::a, true));
    ASTIA_CHECK(capture_equals("a"));

    close_device(first);

    ASTIA_CHECK(!submit_key(first, key::a, true));

    device_handle second = open_device();

    ASTIA_CHECK(second.valid());
    ASTIA_CHECK(second.slot == first.slot);
    ASTIA_CHECK(second.generation != first.generation);

    close_device(second);
}

ASTIA_TEST(input_device_slot_exhaustion) {
    astia::test::timer_reset();

    device_handle handles[4]{};

    for (device_handle& handle : handles) {
        handle = open_device();

        ASTIA_CHECK(handle.valid());
    }

    ASTIA_CHECK(!open_device().valid());

    close_device(handles[2]);

    device_handle reused = open_device();

    ASTIA_CHECK(reused.valid());
    ASTIA_CHECK(reused.slot == handles[2].slot);

    close_device(reused);

    for (device_handle handle : handles) {
        close_device(handle);
    }
}

ASTIA_TEST(input_device_modifiers_and_locks) {
    astia::test::timer_reset();
    clear_capture();

    device_handle device = open_device();

    press_key(device, key::left_shift);
    press_key(device, key::a);
    release_key(device, key::a);
    ASTIA_CHECK(capture_equals("A"));

    release_key(device, key::left_shift);
    press_key(device, key::a);
    release_key(device, key::a);
    ASTIA_CHECK(capture_equals("Aa"));

    // Caps toggles once per press edge, not once per report.
    press_key(device, key::caps_lock);
    press_key(device, key::caps_lock);
    release_key(device, key::caps_lock);
    press_key(device, key::a);
    release_key(device, key::a);
    ASTIA_CHECK(capture_equals("AaA"));

    press_key(device, key::caps_lock);
    release_key(device, key::caps_lock);
    press_key(device, key::a);
    release_key(device, key::a);
    ASTIA_CHECK(capture_equals("AaAa"));

    close_device(device);
}

ASTIA_TEST(input_device_keypad_num_lock) {
    astia::test::timer_reset();
    clear_capture();

    device_handle device = open_device();

    press_key(device, key::keypad_8);
    release_key(device, key::keypad_8);
    ASTIA_CHECK(capture_equals("\x1b[A"));

    press_key(device, key::num_lock);
    release_key(device, key::num_lock);
    press_key(device, key::keypad_8);
    release_key(device, key::keypad_8);
    ASTIA_CHECK(capture_equals("\x1b[A"
                               "8"));

    close_device(device);
}

ASTIA_TEST(input_device_repeat_timing) {
    astia::test::timer_reset();
    clear_capture();

    device_handle device = open_device();

    press_key(device, key::a);
    ASTIA_CHECK(capture_equals("a"));

    astia::test::timer_advance(499);
    ASTIA_CHECK(capture_equals("a"));

    astia::test::timer_advance(1);
    ASTIA_CHECK(capture_equals("aa"));

    astia::test::timer_advance(34);
    ASTIA_CHECK(capture_equals("aaa"));

    // A second make code for a held key must not emit or restart repeat.
    press_key(device, key::a);
    ASTIA_CHECK(capture_equals("aaa"));

    release_key(device, key::a);
    astia::test::timer_advance(1000);
    ASTIA_CHECK(capture_equals("aaa"));

    close_device(device);
}

ASTIA_TEST(input_device_repeat_follows_latest_key) {
    astia::test::timer_reset();
    clear_capture();

    device_handle device = open_device();

    press_key(device, key::a);
    astia::test::timer_advance(100);
    press_key(device, key::b);
    ASTIA_CHECK(capture_equals("ab"));

    astia::test::timer_advance(400);
    ASTIA_CHECK(capture_equals("ab"));

    astia::test::timer_advance(100);
    ASTIA_CHECK(capture_equals("abb"));

    release_key(device, key::b);
    astia::test::timer_advance(1000);
    ASTIA_CHECK(capture_equals("abb"));

    close_device(device);
}

ASTIA_TEST(input_device_repeat_uses_current_modifiers) {
    astia::test::timer_reset();
    clear_capture();

    device_handle device = open_device();

    press_key(device, key::a);
    press_key(device, key::left_shift);
    astia::test::timer_advance(500);
    ASTIA_CHECK(capture_equals("aA"));

    release_key(device, key::a);
    release_key(device, key::left_shift);

    // Modifiers alone never repeat.
    clear_capture();
    press_key(device, key::left_shift);
    astia::test::timer_advance(1000);
    ASTIA_CHECK(capture_equals(""));

    close_device(device);
}

ASTIA_TEST(input_device_reset_stops_repeat_and_stuck_keys) {
    astia::test::timer_reset();
    clear_capture();

    device_handle device = open_device();

    press_key(device, key::a);
    astia::test::timer_advance(100);

    reset_device(device);
    astia::test::timer_advance(1000);
    ASTIA_CHECK(capture_equals("a"));

    // The held-key record was cleared, so the next press is a new edge.
    press_key(device, key::a);
    ASTIA_CHECK(capture_equals("aa"));

    close_device(device);
}

ASTIA_TEST(input_device_repeat_is_per_device) {
    astia::test::timer_reset();
    clear_capture();

    device_handle first  = open_device();
    device_handle second = open_device();

    press_key(first, key::a);
    press_key(second, key::b);
    ASTIA_CHECK(capture_equals("ab"));

    astia::test::timer_advance(500);
    ASTIA_CHECK(capture_equals("abab"));

    release_key(first, key::a);
    astia::test::timer_advance(34);
    ASTIA_CHECK(capture_equals("ababb"));

    close_device(first);
    close_device(second);
}

ASTIA_TEST(input_device_meta_prefix) {
    astia::test::timer_reset();
    clear_capture();

    device_handle device = open_device();

    press_key(device, key::left_alt);
    press_key(device, key::a);
    release_key(device, key::a);
    ASTIA_CHECK(capture_equals("\x1b"
                               "a"));

    release_key(device, key::left_alt);
    close_device(device);
}

ASTIA_TEST(input_device_ctrl_alt_function_switches_terminal) {
    astia::test::timer_reset();
    clear_capture();

    astia::dev::switch_count = 0;

    device_handle device = open_device();

    press_key(device, key::left_ctrl);
    press_key(device, key::left_alt);
    press_key(device, key::f2);

    ASTIA_CHECK(astia::dev::switch_count == 1);
    ASTIA_CHECK(astia::dev::switched_terminal == 1);
    ASTIA_CHECK(captured_length == 0);

    release_key(device, key::f2);
    release_key(device, key::left_alt);
    release_key(device, key::left_ctrl);

    // Without the modifiers the function key still reaches the terminal.
    press_key(device, key::f2);
    ASTIA_CHECK(capture_equals("\x1bOQ"));

    release_key(device, key::f2);
    close_device(device);
}

ASTIA_TEST(input_device_publishes_key_edges) {
    device_handle device = open_device();

    clear_published();
    astia::input::set_event_publisher(capture_published);

    press_key(device, key::a);
    release_key(device, key::a);
    press_key(device, key::left_shift);
    release_key(device, key::left_shift);

    astia::input::set_event_publisher(nullptr);
    close_device(device);

    ASTIA_CHECK(published_count == 4);
    ASTIA_CHECK(published[0].code == key::a);
    ASTIA_CHECK(published[0].pressed);
    ASTIA_CHECK(!published[1].pressed);
    ASTIA_CHECK(published[2].code == key::left_shift);
    ASTIA_CHECK(published[2].modifiers.shift());
    ASTIA_CHECK(!published[3].modifiers.shift());
}

ASTIA_TEST(input_device_publishes_pointer_samples) {
    device_handle device = open_device();

    published_pointer_count = 0;

    astia::input::set_pointer_publisher(capture_pointer);

    ASTIA_CHECK(submit(device, astia::input::pointer_event{7, -3, 1, 0x02}));
    ASTIA_CHECK(submit(device, astia::input::pointer_event{0, 0, 0, 0}));

    astia::input::set_pointer_publisher(nullptr);
    close_device(device);

    ASTIA_CHECK(published_pointer_count == 2);
    ASTIA_CHECK(published_pointer[0].dx == 7);
    ASTIA_CHECK(published_pointer[0].dy == -3);
    ASTIA_CHECK(published_pointer[0].wheel == 1);
    ASTIA_CHECK(published_pointer[0].buttons == 0x02);
    ASTIA_CHECK(published_pointer[1].buttons == 0);

    // A stale handle is rejected before the publisher runs.
    ASTIA_CHECK(!submit(device, astia::input::pointer_event{1, 1, 0, 0}));
    ASTIA_CHECK(published_pointer_count == 2);
}
