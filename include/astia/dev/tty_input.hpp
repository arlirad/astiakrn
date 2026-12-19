#pragma once

#include <astia/common.hpp>

namespace astia::dev {
    /// Forward one layout-mapped byte to the virtual terminal input path.
    /// The module owns scan-code decoding and layout; the kernel owns the
    /// terminal line discipline.
    bool tty_input_write(u8 byte);

    /// True when the active terminal can accept another input byte.  A
    /// receiver that masked itself after tty_input_write() dropped a byte
    /// re-checks this before deciding to stay masked.
    bool tty_input_has_space();

    /// Number of virtual terminals behind the input path (0 when the
    /// platform has no console).
    u32 tty_terminal_count();

    /// Make virtual terminal `index` (0-based) active.  Returns false when it
    /// does not exist.
    bool tty_switch_terminal(u32 index);
} // namespace astia::dev
