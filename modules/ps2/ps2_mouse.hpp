#pragma once

#include <astia/input/event.hpp>

#include "ps2_controller.hpp"

namespace astia::ps2 {
    /// PS/2 auxiliary-port mouse: packet assembly for the 3-byte protocol and
    /// the 4-byte IntelliMouse extension (wheel + two extra buttons).
    class ps2_mouse {
        public:
        constexpr ps2_mouse(ps2_controller& controller, astia::input::pointer_sink sink)
            : _controller(controller), _sink(sink) {}

        /// Reset the device, select the IntelliMouse sample-rate sequence when
        /// the device answers with its wheel id, and enable data reporting.
        ps2_error initialize();

        /// Bounded ISR drain: never waits and never blocks the controller.
        /// Returns the number of auxiliary bytes consumed.
        u32 irq();

        /// Feed one auxiliary-port byte. A byte without the always-set bit 3
        /// is an out-of-sync byte: the partial packet is dropped and the byte
        /// is ignored. Returns false only when the event sink rejected a
        /// completed packet.
        bool feed(u8 byte);

        /// Bytes per packet selected by initialize(): 3, or 4 for IntelliMouse.
        u32 packet_size() const {
            return _packet_size;
        }

        private:
        static constexpr u32 max_drain_bytes = 64;

        ps2_error reset_to_defaults();
        ps2_error select_packet_format();
        void      reset_packet();
        bool      emit_packet();

        ps2_controller&            _controller;
        astia::input::pointer_sink _sink;
        u8                         _packet[4]{};
        u32                        _length      = 0;
        u32                        _packet_size = 3;
    };
} // namespace astia::ps2
