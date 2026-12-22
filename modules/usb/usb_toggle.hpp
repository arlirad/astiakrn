#pragma once

#include <stdint.h>

// The data toggle is shared by every USB controller driver: it is part of the
// USB wire protocol, not of one host controller's interface.
namespace astia::usb {
    /// The endpoint's data toggle after `transferred` bytes moved.
    ///
    /// USB 2.0 section 8.6.1: the toggle flips after every successful packet,
    /// short or not - a short packet is still a successful transaction - and a
    /// completed zero-length packet is one packet as well.  The packet count
    /// is the ceiling of the byte count over the packet size, with a minimum
    /// of one for a completed transfer.
    constexpr bool advance_data_toggle(bool toggle, uint32_t transferred,
                                       uint16_t max_packet) {
        if (max_packet == 0)
            return toggle;

        // Quotient plus remainder instead of (transferred + max_packet - 1):
        // the sum can overflow for a large transfer.
        uint32_t packets = transferred / max_packet;

        if (transferred == 0 || transferred % max_packet != 0)
            ++packets;

        // One flip per packet; an even count lands on the same bit.
        return (packets & 1u) != 0 ? !toggle : toggle;
    }
} // namespace astia::usb
