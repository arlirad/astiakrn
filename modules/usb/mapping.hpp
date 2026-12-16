#pragma once

#include <astia/common.hpp>
#include <astia/input/key.hpp>
#include <astia/mapping.hpp>

#include <stdint.h>

namespace astia::usb::hid {
    /// Tagged HID usage code: an 8-bit value that cannot be confused with a
    /// PS/2 scan code even though both are bytes.
    struct usage {
        uint8_t value = 0;
    };

    /// Tagged HID modifier bit (0..7).
    struct modifier_bit {
        uint8_t value = 0;
    };
} // namespace astia::usb::hid

namespace astia {
    /// Boot-keyboard usage to the input core's common key identity.
    template <>
    struct mapper<input::key, usb::hid::usage> {
        static constexpr optional<input::key> from(usb::hid::usage code) {
            using key = input::key;

            const uint8_t usage = code.value;

            if (usage >= 0x04 && usage <= 0x1d)
                return static_cast<key>(static_cast<uint16_t>(key::a) + usage - 0x04);

            if (usage >= 0x1e && usage <= 0x27) {
                const uint8_t index = usage - 0x1e;

                // Usages 0x1e..0x27 are the digits 1..9 then 0.
                return index == 9 ? key::digit_0
                                  : static_cast<key>(static_cast<uint16_t>(key::digit_1) +
                                                     index);
            }

            switch (usage) {
            case 0x28:
                return key::enter;
            case 0x29:
                return key::escape;
            case 0x2a:
                return key::backspace;
            case 0x2b:
                return key::tab;
            case 0x2c:
                return key::space;
            case 0x2d:
                return key::minus;
            case 0x2e:
                return key::equals;
            case 0x2f:
                return key::left_bracket;
            case 0x30:
                return key::right_bracket;
            case 0x31:
                return key::backslash;
            case 0x33:
                return key::semicolon;
            case 0x34:
                return key::quote;
            case 0x35:
                return key::backtick;
            case 0x36:
                return key::comma;
            case 0x37:
                return key::period;
            case 0x38:
                return key::slash;
            case 0x39:
                return key::caps_lock;
            case 0x3a:
                return key::f1;
            case 0x3b:
                return key::f2;
            case 0x3c:
                return key::f3;
            case 0x3d:
                return key::f4;
            case 0x3e:
                return key::f5;
            case 0x3f:
                return key::f6;
            case 0x40:
                return key::f7;
            case 0x41:
                return key::f8;
            case 0x42:
                return key::f9;
            case 0x43:
                return key::f10;
            case 0x44:
                return key::f11;
            case 0x45:
                return key::f12;
            case 0x46:
                return key::print_screen;
            case 0x47:
                return key::scroll_lock;
            case 0x48:
                return key::pause;
            case 0x49:
                return key::insert;
            case 0x4a:
                return key::home;
            case 0x4b:
                return key::page_up;
            case 0x4c:
                return key::delete_key;
            case 0x4d:
                return key::end;
            case 0x4e:
                return key::page_down;
            case 0x4f:
                return key::right;
            case 0x50:
                return key::left;
            case 0x51:
                return key::down;
            case 0x52:
                return key::up;
            case 0x53:
                return key::num_lock;
            case 0x54:
                return key::keypad_divide;
            case 0x55:
                return key::keypad_multiply;
            case 0x56:
                return key::keypad_minus;
            case 0x57:
                return key::keypad_plus;
            case 0x58:
                return key::keypad_enter;
            case 0x59:
                return key::keypad_1;
            case 0x5a:
                return key::keypad_2;
            case 0x5b:
                return key::keypad_3;
            case 0x5c:
                return key::keypad_4;
            case 0x5d:
                return key::keypad_5;
            case 0x5e:
                return key::keypad_6;
            case 0x5f:
                return key::keypad_7;
            case 0x60:
                return key::keypad_8;
            case 0x61:
                return key::keypad_9;
            case 0x62:
                return key::keypad_0;
            case 0x63:
                return key::keypad_decimal;
            case 0x65:
                return key::application;
            default:
                return {};
            }
        }
    };

    /// HID modifier bit to the common modifier key identity.
    template <>
    struct mapper<input::key, usb::hid::modifier_bit> {
        static constexpr optional<input::key> from(usb::hid::modifier_bit bit) {
            using key = input::key;

            switch (bit.value) {
            case 0:
                return key::left_ctrl;
            case 1:
                return key::left_shift;
            case 2:
                return key::left_alt;
            case 3:
                return key::left_gui;
            case 4:
                return key::right_ctrl;
            case 5:
                return key::right_shift;
            case 6:
                return key::right_alt;
            case 7:
                return key::right_gui;
            default:
                return {};
            }
        }
    };
} // namespace astia
