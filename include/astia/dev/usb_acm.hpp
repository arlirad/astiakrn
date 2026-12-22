#pragma once

#include <astia/common.hpp>

// Terminal side of a USB CDC-ACM function.  The USB controller driver lives
// in a module and owns the wire; the kernel owns the line discipline, so the
// transport pushes host bytes into a tty and drains what the tty queues.
namespace astia::dev {
    /// Publish a CDC-ACM terminal as /dev/<name>.  Returns false when the
    /// device registry or the terminal node is unavailable.
    bool usb_acm_init(const char* name);

    /// Space left in the terminal's input ring: bytes the host may send now.
    u32 usb_acm_input_space();

    /// Deliver host bytes to the line discipline; returns the count taken.
    u32 usb_acm_input(const u8* data, u32 length);

    /// Drain output queued by the line discipline; returns the byte count.
    u32 usb_acm_output(u8* data, u32 capacity);

    /// True while the line discipline has output queued for the host.
    bool usb_acm_output_pending();

    /// The transport sent the last queued packet; lets pollers re-check.
    void usb_acm_output_done();

    /// Wake hook the transport registers: called when queued output appears
    /// or when a read frees input space, so the driver can retry its
    /// endpoints without waiting for an unrelated interrupt.
    using usb_acm_wake = void (*)(void* context);

    void usb_acm_set_wake(usb_acm_wake wake, void* context);
} // namespace astia::dev
