#pragma once

#include <astia/common.hpp>
#include <astia/input/key.hpp>

namespace astia::input {
    /// Aggregated keyboard state. Modifiers are tracked on both sides; locks
    /// are toggled on the press edge by the input core.
    struct modifiers {
        bool left_shift  = false;
        bool right_shift = false;
        bool left_ctrl   = false;
        bool right_ctrl  = false;
        bool left_alt    = false;
        bool right_alt   = false;
        bool left_gui    = false;
        bool right_gui   = false;
        bool caps_lock   = false;
        bool num_lock    = false;
        bool scroll_lock = false;

        constexpr bool shift() const {
            return left_shift || right_shift;
        }

        constexpr bool ctrl() const {
            return left_ctrl || right_ctrl;
        }

        constexpr bool alt() const {
            return left_alt || right_alt;
        }

        constexpr bool gui() const {
            return left_gui || right_gui;
        }
    };

    /// Bounded terminal byte sequence. Eight bytes cover the longest xterm
    /// form (`ESC [ 2 4 ; 7 ~`).
    struct byte_sequence {
        static constexpr u8 capacity = 8;

        u8 bytes[capacity]{};
        u8 length = 0;

        constexpr bool empty() const {
            return length == 0;
        }
    };

    /// Applies a modifier key transition. Locks are ignored here; the core
    /// toggles them once per press edge with toggle_lock().
    void apply_modifier(key code, bool pressed, modifiers& state);

    /// Toggles one lock state. Call only for a lock press edge.
    void toggle_lock(key code, modifiers& state);

    /// Translates one key with the given state into terminal bytes. Keys with
    /// no terminal representation (modifiers, locks, unmapped extras) return
    /// an empty sequence.
    byte_sequence translate(key code, const modifiers& state);
} // namespace astia::input
