#pragma once

#include <astia/common.hpp>

namespace astia::input {
    /// Device-neutral logical key identity shared by every keyboard driver.
    ///
    /// Transports map their native codes onto these values (PS/2 set-2 scan
    /// codes, USB HID usages); the input core never sees a transport code.
    /// The order keeps the letters, top-row digits and keypad digits
    /// contiguous where the keymap relies on ranges.
    enum class key : u16 {
        none = 0,

        a,
        b,
        c,
        d,
        e,
        f,
        g,
        h,
        i,
        j,
        k,
        l,
        m,
        n,
        o,
        p,
        q,
        r,
        s,
        t,
        u,
        v,
        w,
        x,
        y,
        z,

        digit_0,
        digit_1,
        digit_2,
        digit_3,
        digit_4,
        digit_5,
        digit_6,
        digit_7,
        digit_8,
        digit_9,

        backtick,
        minus,
        equals,
        left_bracket,
        right_bracket,
        backslash,
        semicolon,
        quote,
        comma,
        period,
        slash,

        escape,
        backspace,
        tab,
        enter,
        space,

        left_shift,
        right_shift,
        left_ctrl,
        right_ctrl,
        left_alt,
        right_alt,
        left_gui,
        right_gui,

        caps_lock,
        num_lock,
        scroll_lock,

        insert,
        delete_key,
        home,
        end,
        page_up,
        page_down,
        up,
        down,
        left,
        right,

        f1,
        f2,
        f3,
        f4,
        f5,
        f6,
        f7,
        f8,
        f9,
        f10,
        f11,
        f12,

        keypad_0,
        keypad_1,
        keypad_2,
        keypad_3,
        keypad_4,
        keypad_5,
        keypad_6,
        keypad_7,
        keypad_8,
        keypad_9,
        keypad_decimal,
        keypad_divide,
        keypad_multiply,
        keypad_minus,
        keypad_plus,
        keypad_enter,

        application,
        print_screen,
        pause,

        count
    };

    constexpr usz key_count = static_cast<usz>(key::count);

    constexpr bool is_letter(key code) {
        return code >= key::a && code <= key::z;
    }

    constexpr bool is_digit(key code) {
        return code >= key::digit_0 && code <= key::digit_9;
    }

    constexpr bool is_modifier(key code) {
        switch (code) {
        case key::left_shift:
        case key::right_shift:
        case key::left_ctrl:
        case key::right_ctrl:
        case key::left_alt:
        case key::right_alt:
        case key::left_gui:
        case key::right_gui:
            return true;
        default:
            return false;
        }
    }

    constexpr bool is_lock(key code) {
        return code == key::caps_lock || code == key::num_lock ||
               code == key::scroll_lock;
    }

    constexpr bool is_keypad(key code) {
        return code >= key::keypad_0 && code <= key::keypad_enter;
    }
} // namespace astia::input
