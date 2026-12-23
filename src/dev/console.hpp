#pragma once

#include <astia/common.hpp>
#include <astia/fs.hpp>
#include <astia/mm/shptr.hpp>

namespace astia::dev {
    class console_backend {
        public:
        virtual bool write_byte(u8 byte) = 0;

        /// Push output buffered by the backend after a batch of bytes.
        virtual void flush() {}

        /// The tty drained its input ring.  A backend that masked its
        /// receive interrupt because the ring was full re-arms it here;
        /// backends without receive flow control do nothing.
        virtual void input_space() {}

        /// Text grid of the display, for TIOCGWINSZ.  Backends without one
        /// keep the tty default.
        virtual bool window_size(u32& columns, u32& rows) const {
            (void) columns;
            (void) rows;

            return false;
        }
    };

    bool register_console(const char* canonical_path);
    bool register_console(const char* canonical_path, console_backend* backend);
    /// Change the path used for process standard streams without touching the
    /// diagnostic console backend.
    bool select_console_path(const char* canonical_path);
    /// Replace the backend that receives diagnostic console bytes without
    /// changing the path used for process standard streams.  The previous
    /// backend keeps receiving the same bytes as a diagnostic mirror, so a
    /// graphical console does not silence the serial line.
    bool select_console_backend(console_backend* backend);
    /// Hand the diagnostic console to `backend` and first replay the output
    /// it has not seen yet into it, so a graphical terminal that takes over
    /// from the early UART console shows the log from the earliest retained
    /// line.  The previous backend stays as the mirror and is not replayed
    /// into, because it already received those bytes live.
    ///
    /// The history is a single-consumer boot buffer: a handover consumes it,
    /// so a later handover to another backend only receives output since the
    /// previous one, not the whole boot log.  Handing over to the backend
    /// that is already selected only retries a refused backlog.
    bool console_handover(console_backend* backend);
    /// Allow the graphical console to take over when a framebuffer exists.
    /// Test kernels keep the serial console so their QEMU harness can read it.
    void        set_framebuffer_console(bool enabled);
    bool        framebuffer_console_enabled();
    const char* selected_console_path();
    bool        console_backend_available();
    bool        console_putc(u8 byte);
    /// Push backend-buffered output after a batch of console bytes.
    void console_flush();

    /// Serialize a display handoff with console writers.  `operation` runs
    /// with the console lock held (writers cannot interleave), and backend
    /// flushes stay gated until console_handoff_resume() finishes.  The
    /// suspend returns false when a handoff is already active or the
    /// operation refuses.
    bool console_handoff_suspend(bool (*operation)(void* context), void* context);
    void console_handoff_resume(bool (*operation)(void* context), void* context);
    /// Write a byte to the diagnostic mirror only.  A console device that owns
    /// its own backend uses this so graphical output stays visible on serial.
    bool console_mirror_putc(u8 byte);

    /// Enable or disable the diagnostic mirror.  The mirror forwards
    /// console bytes to the backend the graphical console took over from;
    /// disabling it stops the (possibly slow) duplicate writes.
    void                     console_mirror_set_enabled(bool enabled);
    mm::shptr<fs::open_file> open_console(u32 flags);

    /// Register a `/dev/console` tty node backed by `backend` and make it the
    /// process console.  Platforms whose serial console is not a 16550 tty
    /// driver (the AArch64 PL011) use this so process standard streams have a
    /// real character device.
    bool serial_console_init(console_backend* backend);
} // namespace astia::dev
