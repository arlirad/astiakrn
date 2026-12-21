#pragma once

#include <astia/common.hpp>

// Pure receive-descriptor classification for the sun4m Lance driver.
//
// The descriptor ring itself is hardware memory, but the decision what to do
// with one completed descriptor - deliver it, drop it, or stop because the
// device still owns it - is plain logic.  Keeping it here lets the host test
// cover every flag combination without an emulated Lance.
namespace astia::plat::sparc_sun4m::lance::detail {
    // Receive descriptor flags (Am7990 R1 word).
    constexpr u8 r1_own = 0x80;
    constexpr u8 r1_err = 0x40;
    constexpr u8 r1_ofl = 0x10;
    constexpr u8 r1_pok = 0x03;

    enum class rx_action : u8 {
        stop,     // the device still owns this descriptor (and the rest)
        deliver,  // a complete, error-free frame
        discard,  // completed but unusable
        overflow, // completed with a FIFO overrun
    };

    struct rx_verdict {
        rx_action action;
        u32       payload_length; // bytes after the 4-byte FCS; deliver only
    };

    /// Classify one receive descriptor.  `message_length` is the raw R1
    /// length word (12 significant bits); `capacity` is the receive buffer
    /// size.  A frame is delivered only when the device marked it OK, raised
    /// no error, carries more than the 4-byte FCS and fits the buffer.
    inline rx_verdict classify_rx_descriptor(u8 flags, u32 message_length, u32 capacity) {
        if ((flags & r1_own) != 0)
            return {rx_action::stop, 0};

        const u32 length = message_length & 0xfff;

        if ((flags & r1_pok) == r1_pok && (flags & r1_err) == 0 && length > 4 &&
            length <= capacity)
            return {rx_action::deliver, length - 4};

        if ((flags & r1_ofl) != 0)
            return {rx_action::overflow, 0};

        return {rx_action::discard, 0};
    }
} // namespace astia::plat::sparc_sun4m::lance::detail
