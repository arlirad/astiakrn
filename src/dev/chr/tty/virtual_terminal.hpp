#pragma once

#include <astia/common.hpp>
#include <astia/gfx/device.hpp>

namespace astia::dev {
    class console_backend;
    class framebuffer_console;
    class virtual_tty;

    /// Number of virtual terminals the framebuffer console brings up.
    inline constexpr u32 virtual_terminal_limit = 8;

    /// Create the VT table.  With a framebuffer every slot gets its own
    /// renderer and `/dev/ttyN`; without one a single tty is registered so the
    /// serial console keeps its line discipline.
    bool virtual_terminal_init(framebuffer_console* display);

    /// Register the virtual terminal nodes and make the active VT the console path.
    bool virtual_terminal_register_console();

    /// Bind the serial backend to the first VT (the AArch64 console path).
    bool virtual_terminal_bind_serial(console_backend* backend);

    /// Switch display, input and `/dev/ttyN` to slot `index` (0-based).
    bool virtual_terminal_switch(u32 index);

    /// Rebind every VT renderer to `canvas` (display handoff).  With
    /// `show_active` the active VT repaints its preserved grid immediately.
    void virtual_terminal_rebind_display(const gfx::canvas& canvas, bool show_active);

    /// Handle the VT ioctls shared by every `/dev/ttvN`: VT_ACTIVATE,
    /// VT_WAITACTIVE and VT_GETSTATE.  Returns -ENOTTY for anything else so the
    /// caller can fall back to the tty's own ioctls.
    long virtual_terminal_ioctl(u64 request, void* argument, usz size);

    u32 virtual_terminal_count();
    u32 virtual_terminal_active();

    /// Active VT, or null before initialization.
    virtual_tty* virtual_terminal_active_tty();

    /// Feed one byte to the active VT.
    bool virtual_terminal_input(u8 byte);

    /// True when the active VT can accept another input byte.
    bool virtual_terminal_input_has_space();

    bool virtual_terminal_usb_input(const void* buffer, u32 length);
} // namespace astia::dev
