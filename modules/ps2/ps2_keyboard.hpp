#pragma once

#include <astia/input/event.hpp>

#include "ps2_controller.hpp"
#include "scancode.hpp"

namespace astia::ps2 {
    class ps2_keyboard {
        public:
        constexpr ps2_keyboard(ps2_controller& controller, astia::input::event_sink sink)
            : _controller(controller), _sink(sink) {}

        /// Reset the keyboard and select untranslated scan-code set 2.
        ps2_error initialize();

        /// Bounded ISR drain: never waits and never blocks the controller.
        /// Returns the number of first-port bytes consumed.
        u32 irq();

        /// Feed one scan-code byte. The decoder maps it to a normalized input
        /// event; modifiers, locks and repeat are the input core's job.
        /// Returns false only when the event sink rejected an event.
        bool feed(u8 byte);

        private:
        static constexpr u32 max_drain_bytes = 64;

        ps2_controller&          _controller;
        set2_decoder             _decoder;
        astia::input::event_sink _sink;
    };
} // namespace astia::ps2
