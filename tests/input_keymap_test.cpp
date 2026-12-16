#include <astia/input/event.hpp>
#include <astia/input/key.hpp>

#include "keymap.hpp"
#include "test.hpp"

using astia::input::apply_modifier;
using astia::input::byte_sequence;
using astia::input::key;
using astia::input::key_event;
using astia::input::modifiers;
using astia::input::toggle_lock;
using astia::input::translate;

namespace {
    bool equals(const byte_sequence& sequence, const void* data, astia::u8 length) {
        if (sequence.length != length)
            return false;

        const auto* expected = static_cast<const astia::u8*>(data);

        for (astia::u8 i = 0; i < length; ++i) {
            if (sequence.bytes[i] != expected[i])
                return false;
        }

        return true;
    }

    template <astia::usz N>
    bool equals(const byte_sequence& sequence, const char (&text)[N]) {
        return equals(sequence, text, static_cast<astia::u8>(N - 1));
    }

    bool equals(const byte_sequence& sequence, astia::u8 byte) {
        return equals(sequence, &byte, 1);
    }

    modifiers shifted() {
        modifiers state;

        state.left_shift = true;

        return state;
    }

    modifiers caps() {
        modifiers state;

        state.caps_lock = true;

        return state;
    }

    modifiers controlled() {
        modifiers state;

        state.left_ctrl = true;

        return state;
    }

    modifiers alted() {
        modifiers state;

        state.left_alt = true;

        return state;
    }

    modifiers numeric_keypad() {
        modifiers state;

        state.num_lock = true;

        return state;
    }
} // namespace

ASTIA_TEST(input_event_shape) {
    key_event event;

    ASTIA_CHECK(!event.valid());
    ASTIA_CHECK(event.code == key::none);
    ASTIA_CHECK(!event.pressed);

    event = {key::a, true};

    ASTIA_CHECK(event.valid());
    ASTIA_CHECK(event.code == key::a);
    ASTIA_CHECK(event.pressed);
}

ASTIA_TEST(input_key_classification) {
    ASTIA_CHECK(astia::input::is_letter(key::a));
    ASTIA_CHECK(astia::input::is_letter(key::z));
    ASTIA_CHECK(!astia::input::is_letter(key::digit_0));
    ASTIA_CHECK(astia::input::is_digit(key::digit_0));
    ASTIA_CHECK(astia::input::is_digit(key::digit_9));
    ASTIA_CHECK(!astia::input::is_digit(key::a));
    ASTIA_CHECK(astia::input::is_modifier(key::left_shift));
    ASTIA_CHECK(astia::input::is_modifier(key::right_gui));
    ASTIA_CHECK(!astia::input::is_modifier(key::caps_lock));
    ASTIA_CHECK(astia::input::is_lock(key::caps_lock));
    ASTIA_CHECK(astia::input::is_lock(key::num_lock));
    ASTIA_CHECK(astia::input::is_lock(key::scroll_lock));
    ASTIA_CHECK(!astia::input::is_lock(key::a));
    ASTIA_CHECK(astia::input::is_keypad(key::keypad_0));
}

ASTIA_TEST(input_keymap_letters_shift_caps_and_control) {
    ASTIA_CHECK(equals(translate(key::a, {}), "a"));
    ASTIA_CHECK(equals(translate(key::a, shifted()), "A"));
    ASTIA_CHECK(equals(translate(key::a, caps()), "A"));
    ASTIA_CHECK(equals(translate(key::z, caps()), "Z"));

    modifiers both = caps();

    both.left_shift = true;

    ASTIA_CHECK(equals(translate(key::a, both), "a"));

    ASTIA_CHECK(equals(translate(key::a, controlled()), astia::u8{0x01}));
    ASTIA_CHECK(equals(translate(key::z, controlled()), astia::u8{0x1a}));
}

ASTIA_TEST(input_keymap_digits_and_punctuation) {
    ASTIA_CHECK(equals(translate(key::digit_1, {}), "1"));
    ASTIA_CHECK(equals(translate(key::digit_1, shifted()), "!"));
    ASTIA_CHECK(equals(translate(key::digit_0, shifted()), ")"));
    ASTIA_CHECK(equals(translate(key::minus, {}), "-"));
    ASTIA_CHECK(equals(translate(key::minus, shifted()), "_"));
    ASTIA_CHECK(equals(translate(key::equals, {}), "="));
    ASTIA_CHECK(equals(translate(key::equals, shifted()), "+"));
    ASTIA_CHECK(equals(translate(key::left_bracket, {}), "["));
    ASTIA_CHECK(equals(translate(key::left_bracket, shifted()), "{"));
    ASTIA_CHECK(equals(translate(key::right_bracket, {}), "]"));
    ASTIA_CHECK(equals(translate(key::right_bracket, shifted()), "}"));
    ASTIA_CHECK(equals(translate(key::backslash, {}), "\\"));
    ASTIA_CHECK(equals(translate(key::backslash, shifted()), "|"));
    ASTIA_CHECK(equals(translate(key::semicolon, {}), ";"));
    ASTIA_CHECK(equals(translate(key::semicolon, shifted()), ":"));
    ASTIA_CHECK(equals(translate(key::quote, {}), "'"));
    ASTIA_CHECK(equals(translate(key::quote, shifted()), "\""));
    ASTIA_CHECK(equals(translate(key::comma, {}), ","));
    ASTIA_CHECK(equals(translate(key::comma, shifted()), "<"));
    ASTIA_CHECK(equals(translate(key::period, {}), "."));
    ASTIA_CHECK(equals(translate(key::period, shifted()), ">"));
    ASTIA_CHECK(equals(translate(key::slash, {}), "/"));
    ASTIA_CHECK(equals(translate(key::slash, shifted()), "?"));
    ASTIA_CHECK(equals(translate(key::backtick, {}), "`"));
    ASTIA_CHECK(equals(translate(key::backtick, shifted()), "~"));
}

ASTIA_TEST(input_keymap_control_bytes) {
    ASTIA_CHECK(equals(translate(key::space, controlled()), astia::u8{0x00}));
    ASTIA_CHECK(equals(translate(key::left_bracket, controlled()), astia::u8{0x1b}));
    ASTIA_CHECK(equals(translate(key::backslash, controlled()), astia::u8{0x1c}));
    ASTIA_CHECK(equals(translate(key::right_bracket, controlled()), astia::u8{0x1d}));

    modifiers ctrl_shift = controlled();

    ctrl_shift.left_shift = true;

    ASTIA_CHECK(equals(translate(key::digit_6, ctrl_shift), astia::u8{0x1e}));
    ASTIA_CHECK(equals(translate(key::minus, ctrl_shift), astia::u8{0x1f}));
}

ASTIA_TEST(input_keymap_editing_keys) {
    ASTIA_CHECK(equals(translate(key::escape, {}), astia::u8{0x1b}));
    ASTIA_CHECK(equals(translate(key::backspace, {}), astia::u8{0x7f}));
    ASTIA_CHECK(equals(translate(key::tab, {}), astia::u8{'\t'}));
    ASTIA_CHECK(equals(translate(key::enter, {}), astia::u8{'\r'}));
    ASTIA_CHECK(equals(translate(key::space, {}), " "));
}

ASTIA_TEST(input_keymap_navigation_plain) {
    ASTIA_CHECK(equals(translate(key::up, {}), "\x1b[A"));
    ASTIA_CHECK(equals(translate(key::down, {}), "\x1b[B"));
    ASTIA_CHECK(equals(translate(key::right, {}), "\x1b[C"));
    ASTIA_CHECK(equals(translate(key::left, {}), "\x1b[D"));
    ASTIA_CHECK(equals(translate(key::home, {}), "\x1b[H"));
    ASTIA_CHECK(equals(translate(key::end, {}), "\x1b[F"));
    ASTIA_CHECK(equals(translate(key::insert, {}), "\x1b[2~"));
    ASTIA_CHECK(equals(translate(key::delete_key, {}), "\x1b[3~"));
    ASTIA_CHECK(equals(translate(key::page_up, {}), "\x1b[5~"));
    ASTIA_CHECK(equals(translate(key::page_down, {}), "\x1b[6~"));
    ASTIA_CHECK(equals(translate(key::f1, {}), "\x1bOP"));
    ASTIA_CHECK(equals(translate(key::f4, {}), "\x1bOS"));
    ASTIA_CHECK(equals(translate(key::f5, {}), "\x1b[15~"));
    ASTIA_CHECK(equals(translate(key::f12, {}), "\x1b[24~"));
}

ASTIA_TEST(input_keymap_xterm_modifiers) {
    ASTIA_CHECK(equals(translate(key::left, controlled()), "\x1b[1;5D"));
    ASTIA_CHECK(equals(translate(key::left, alted()), "\x1b[1;3D"));
    ASTIA_CHECK(equals(translate(key::up, shifted()), "\x1b[1;2A"));
    ASTIA_CHECK(equals(translate(key::delete_key, controlled()), "\x1b[3;5~"));
    ASTIA_CHECK(equals(translate(key::f5, shifted()), "\x1b[15;2~"));
    ASTIA_CHECK(equals(translate(key::f1, controlled()), "\x1b[1;5P"));

    modifiers ctrl_alt = controlled();

    ctrl_alt.left_alt = true;

    ASTIA_CHECK(equals(translate(key::home, ctrl_alt), "\x1b[1;7H"));

    modifiers ctrl_shift = controlled();

    ctrl_shift.left_shift = true;

    ASTIA_CHECK(equals(translate(key::right, ctrl_shift), "\x1b[1;6C"));
}

ASTIA_TEST(input_keymap_shift_tab_and_meta) {
    ASTIA_CHECK(equals(translate(key::tab, shifted()), "\x1b[Z"));
    ASTIA_CHECK(equals(translate(key::a, alted()), "\x1b"
                                                   "a"));
    ASTIA_CHECK(equals(translate(key::enter, alted()), "\x1b\r"));

    modifiers ctrl_alt = controlled();

    ctrl_alt.left_alt = true;

    const astia::u8 meta_ctrl_a[] = {0x1b, 0x01};

    ASTIA_CHECK(equals(translate(key::a, ctrl_alt), meta_ctrl_a, sizeof meta_ctrl_a));
}

ASTIA_TEST(input_keymap_keypad_numeric) {
    const modifiers state = numeric_keypad();

    ASTIA_CHECK(equals(translate(key::keypad_0, state), "0"));
    ASTIA_CHECK(equals(translate(key::keypad_5, state), "5"));
    ASTIA_CHECK(equals(translate(key::keypad_9, state), "9"));
    ASTIA_CHECK(equals(translate(key::keypad_decimal, state), "."));
    ASTIA_CHECK(equals(translate(key::keypad_divide, state), "/"));
    ASTIA_CHECK(equals(translate(key::keypad_multiply, state), "*"));
    ASTIA_CHECK(equals(translate(key::keypad_minus, state), "-"));
    ASTIA_CHECK(equals(translate(key::keypad_plus, state), "+"));
    ASTIA_CHECK(equals(translate(key::keypad_enter, state), astia::u8{'\r'}));
}

ASTIA_TEST(input_keymap_keypad_navigation) {
    ASTIA_CHECK(equals(translate(key::keypad_8, {}), "\x1b[A"));
    ASTIA_CHECK(equals(translate(key::keypad_2, {}), "\x1b[B"));
    ASTIA_CHECK(equals(translate(key::keypad_6, {}), "\x1b[C"));
    ASTIA_CHECK(equals(translate(key::keypad_4, {}), "\x1b[D"));
    ASTIA_CHECK(equals(translate(key::keypad_7, {}), "\x1b[H"));
    ASTIA_CHECK(equals(translate(key::keypad_1, {}), "\x1b[F"));
    ASTIA_CHECK(equals(translate(key::keypad_9, {}), "\x1b[5~"));
    ASTIA_CHECK(equals(translate(key::keypad_3, {}), "\x1b[6~"));
    ASTIA_CHECK(equals(translate(key::keypad_0, {}), "\x1b[2~"));
    ASTIA_CHECK(equals(translate(key::keypad_decimal, {}), "\x1b[3~"));
    ASTIA_CHECK(translate(key::keypad_5, {}).empty());

    // Shift inverts NumLock on the numeric overlay.
    ASTIA_CHECK(equals(translate(key::keypad_8, shifted()), "8"));
    ASTIA_CHECK(equals(translate(key::keypad_8, numeric_keypad()), "8"));

    modifiers num_shift = numeric_keypad();

    num_shift.left_shift = true;

    ASTIA_CHECK(equals(translate(key::keypad_8, num_shift), "\x1b[1;2A"));
}

ASTIA_TEST(input_keymap_no_output_keys) {
    ASTIA_CHECK(translate(key::none, {}).empty());
    ASTIA_CHECK(translate(key::left_shift, {}).empty());
    ASTIA_CHECK(translate(key::right_ctrl, shifted()).empty());
    ASTIA_CHECK(translate(key::caps_lock, {}).empty());
    ASTIA_CHECK(translate(key::num_lock, {}).empty());
}

ASTIA_TEST(input_modifier_state_tracks_both_sides) {
    modifiers state;

    apply_modifier(key::left_shift, true, state);
    ASTIA_CHECK(state.shift());
    apply_modifier(key::right_shift, true, state);
    apply_modifier(key::left_shift, false, state);
    ASTIA_CHECK(state.shift());
    apply_modifier(key::right_shift, false, state);
    ASTIA_CHECK(!state.shift());

    apply_modifier(key::left_ctrl, true, state);
    ASTIA_CHECK(state.ctrl());
    apply_modifier(key::left_ctrl, false, state);
    ASTIA_CHECK(!state.ctrl());

    apply_modifier(key::right_alt, true, state);
    ASTIA_CHECK(state.alt());
    apply_modifier(key::right_alt, false, state);
    ASTIA_CHECK(!state.alt());

    apply_modifier(key::left_gui, true, state);
    ASTIA_CHECK(state.gui());
    apply_modifier(key::left_gui, false, state);
    ASTIA_CHECK(!state.gui());

    apply_modifier(key::caps_lock, true, state);
    ASTIA_CHECK(!state.caps_lock);
}

ASTIA_TEST(input_lock_state_toggles) {
    modifiers state;

    toggle_lock(key::caps_lock, state);
    ASTIA_CHECK(state.caps_lock);
    toggle_lock(key::caps_lock, state);
    ASTIA_CHECK(!state.caps_lock);

    toggle_lock(key::num_lock, state);
    ASTIA_CHECK(state.num_lock);
    toggle_lock(key::scroll_lock, state);
    ASTIA_CHECK(state.scroll_lock);

    toggle_lock(key::a, state);
    ASTIA_CHECK(state.num_lock);
    ASTIA_CHECK(state.scroll_lock);
}
