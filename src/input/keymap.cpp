#include "keymap.hpp"

namespace astia::input {
    namespace {
        constexpr char shifted_digits[] = ")!@#$%^&*(";

        constexpr u8 letter_index(key code) {
            return static_cast<u8>(static_cast<u16>(code) - static_cast<u16>(key::a));
        }

        constexpr u8 digit_index(key code) {
            return static_cast<u8>(static_cast<u16>(code) -
                                   static_cast<u16>(key::digit_0));
        }

        struct sequence_builder {
            byte_sequence out;

            void push(u8 byte) {
                if (out.length < byte_sequence::capacity)
                    out.bytes[out.length++] = byte;
            }

            void push_number(u8 value) {
                if (value >= 100)
                    push(static_cast<u8>('0' + value / 100));

                if (value >= 10)
                    push(static_cast<u8>('0' + (value / 10) % 10));

                push(static_cast<u8>('0' + value % 10));
            }

            void csi_letter(u8 final, u8 modifier) {
                push(0x1b);
                push('[');

                if (modifier > 1) {
                    push_number(1);
                    push(';');
                    push_number(modifier);
                }

                push(final);
            }

            void csi_tilde(u8 number, u8 modifier) {
                push(0x1b);
                push('[');
                push_number(number);

                if (modifier > 1) {
                    push(';');
                    push_number(modifier);
                }

                push('~');
            }

            void ss3(u8 final, u8 modifier) {
                push(0x1b);

                if (modifier == 1) {
                    push('O');
                    push(final);

                    return;
                }

                push('[');
                push_number(1);
                push(';');
                push_number(modifier);
                push(final);
            }

            void meta_byte(bool meta, u8 value) {
                if (meta)
                    push(0x1b);

                push(value);
            }
        };

        /// xterm modifier parameter: 1 + shift + 2*alt + 4*ctrl.
        u8 xterm_modifier(const modifiers& state) {
            return static_cast<u8>(1 + (state.shift() ? 1 : 0) + (state.alt() ? 2 : 0) +
                                   (state.ctrl() ? 4 : 0));
        }

        bool control_byte(key code, const modifiers& state, u8& value) {
            if (!state.ctrl())
                return false;

            if (is_letter(code)) {
                value = static_cast<u8>(1 + letter_index(code));

                return true;
            }

            switch (code) {
            case key::space:
                value = 0x00;

                return true;
            case key::left_bracket:
                value = 0x1b;

                return true;
            case key::backslash:
                value = 0x1c;

                return true;
            case key::right_bracket:
                value = 0x1d;

                return true;
            case key::digit_6:
                if (state.shift()) {
                    value = 0x1e;

                    return true;
                }
                return false;
            case key::minus:
                if (state.shift()) {
                    value = 0x1f;

                    return true;
                }
                return false;
            default:
                return false;
            }
        }

        bool single_byte(key code, const modifiers& state, u8& value) {
            if (is_letter(code)) {
                const bool upper = state.shift() != state.caps_lock;

                value = static_cast<u8>((upper ? 'A' : 'a') + letter_index(code));

                return true;
            }

            if (is_digit(code)) {
                const u8 index = digit_index(code);

                value = state.shift() ? static_cast<u8>(shifted_digits[index])
                                      : static_cast<u8>('0' + index);

                return true;
            }

            switch (code) {
            case key::backtick:
                value = static_cast<u8>(state.shift() ? '~' : '`');

                return true;
            case key::minus:
                value = static_cast<u8>(state.shift() ? '_' : '-');

                return true;
            case key::equals:
                value = static_cast<u8>(state.shift() ? '+' : '=');

                return true;
            case key::left_bracket:
                value = static_cast<u8>(state.shift() ? '{' : '[');

                return true;
            case key::right_bracket:
                value = static_cast<u8>(state.shift() ? '}' : ']');

                return true;
            case key::backslash:
                value = static_cast<u8>(state.shift() ? '|' : '\\');

                return true;
            case key::semicolon:
                value = static_cast<u8>(state.shift() ? ':' : ';');

                return true;
            case key::quote:
                value = static_cast<u8>(state.shift() ? '"' : '\'');

                return true;
            case key::comma:
                value = static_cast<u8>(state.shift() ? '<' : ',');

                return true;
            case key::period:
                value = static_cast<u8>(state.shift() ? '>' : '.');

                return true;
            case key::slash:
                value = static_cast<u8>(state.shift() ? '?' : '/');

                return true;
            case key::escape:
                value = 0x1b;

                return true;
            case key::backspace:
                value = 0x7f;

                return true;
            case key::enter:
                value = '\r';

                return true;
            case key::space:
                value = ' ';

                return true;
            default:
                return false;
            }
        }

        bool csi_letter_code(key code, u8& final) {
            switch (code) {
            case key::up:
                final = 'A';

                return true;
            case key::down:
                final = 'B';

                return true;
            case key::right:
                final = 'C';

                return true;
            case key::left:
                final = 'D';

                return true;
            case key::home:
                final = 'H';

                return true;
            case key::end:
                final = 'F';

                return true;
            default:
                return false;
            }
        }

        bool csi_tilde_code(key code, u8& number) {
            switch (code) {
            case key::insert:
                number = 2;

                return true;
            case key::delete_key:
                number = 3;

                return true;
            case key::page_up:
                number = 5;

                return true;
            case key::page_down:
                number = 6;

                return true;
            case key::f5:
                number = 15;

                return true;
            case key::f6:
                number = 17;

                return true;
            case key::f7:
                number = 18;

                return true;
            case key::f8:
                number = 19;

                return true;
            case key::f9:
                number = 20;

                return true;
            case key::f10:
                number = 21;

                return true;
            case key::f11:
                number = 23;

                return true;
            case key::f12:
                number = 24;

                return true;
            default:
                return false;
            }
        }

        bool ss3_code(key code, u8& final) {
            switch (code) {
            case key::f1:
                final = 'P';

                return true;
            case key::f2:
                final = 'Q';

                return true;
            case key::f3:
                final = 'R';

                return true;
            case key::f4:
                final = 'S';

                return true;
            default:
                return false;
            }
        }

        /// Numeric-keypad overlay: with NumLock (inverted by Shift) the keys
        /// produce digits, otherwise they act as navigation keys.
        key resolve_keypad(key code, const modifiers& state) {
            switch (code) {
            case key::keypad_divide:
            case key::keypad_multiply:
            case key::keypad_minus:
            case key::keypad_plus:
            case key::keypad_enter:
                return code;
            default:
                break;
            }

            if (state.num_lock != state.shift())
                return code;

            switch (code) {
            case key::keypad_0:
                return key::insert;
            case key::keypad_1:
                return key::end;
            case key::keypad_2:
                return key::down;
            case key::keypad_3:
                return key::page_down;
            case key::keypad_4:
                return key::left;
            case key::keypad_5:
                return key::none;
            case key::keypad_6:
                return key::right;
            case key::keypad_7:
                return key::home;
            case key::keypad_8:
                return key::up;
            case key::keypad_9:
                return key::page_up;
            case key::keypad_decimal:
                return key::delete_key;
            default:
                return code;
            }
        }

        bool keypad_byte(key code, u8& value) {
            if (code >= key::keypad_0 && code <= key::keypad_9) {
                value = static_cast<u8>('0' + static_cast<u16>(code) -
                                        static_cast<u16>(key::keypad_0));

                return true;
            }

            switch (code) {
            case key::keypad_decimal:
                value = '.';

                return true;
            case key::keypad_divide:
                value = '/';

                return true;
            case key::keypad_multiply:
                value = '*';

                return true;
            case key::keypad_minus:
                value = '-';

                return true;
            case key::keypad_plus:
                value = '+';

                return true;
            case key::keypad_enter:
                value = '\r';

                return true;
            default:
                return false;
            }
        }
    } // namespace

    void apply_modifier(key code, bool pressed, modifiers& state) {
        switch (code) {
        case key::left_shift:
            state.left_shift = pressed;
            break;
        case key::right_shift:
            state.right_shift = pressed;
            break;
        case key::left_ctrl:
            state.left_ctrl = pressed;
            break;
        case key::right_ctrl:
            state.right_ctrl = pressed;
            break;
        case key::left_alt:
            state.left_alt = pressed;
            break;
        case key::right_alt:
            state.right_alt = pressed;
            break;
        case key::left_gui:
            state.left_gui = pressed;
            break;
        case key::right_gui:
            state.right_gui = pressed;
            break;
        default:
            break;
        }
    }

    void toggle_lock(key code, modifiers& state) {
        switch (code) {
        case key::caps_lock:
            state.caps_lock = !state.caps_lock;
            break;
        case key::num_lock:
            state.num_lock = !state.num_lock;
            break;
        case key::scroll_lock:
            state.scroll_lock = !state.scroll_lock;
            break;
        default:
            break;
        }
    }

    byte_sequence translate(key code, const modifiers& state) {
        sequence_builder out;

        if (code == key::none || is_modifier(code) || is_lock(code))
            return out.out;

        if (is_keypad(code)) {
            code = resolve_keypad(code, state);

            if (code == key::none)
                return out.out;

            u8 value = 0;

            if (keypad_byte(code, value)) {
                out.meta_byte(state.alt(), value);

                return out.out;
            }

            // Navigation overlay falls through to the sequence translation.
        }

        u8 value = 0;

        if (control_byte(code, state, value)) {
            out.meta_byte(state.alt(), value);

            return out.out;
        }

        if (code == key::tab) {
            if (state.shift()) {
                out.csi_letter('Z', 1);

                return out.out;
            }

            out.meta_byte(state.alt(), '\t');

            return out.out;
        }

        if (single_byte(code, state, value)) {
            out.meta_byte(state.alt(), value);

            return out.out;
        }

        u8 final = 0;

        if (csi_letter_code(code, final)) {
            out.csi_letter(final, xterm_modifier(state));

            return out.out;
        }

        u8 number = 0;

        if (csi_tilde_code(code, number)) {
            out.csi_tilde(number, xterm_modifier(state));

            return out.out;
        }

        if (ss3_code(code, final)) {
            out.ss3(final, xterm_modifier(state));

            return out.out;
        }

        return out.out;
    }
} // namespace astia::input
