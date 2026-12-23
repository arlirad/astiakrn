#pragma once

#include <astia/common.hpp>

namespace astia::boot {
    inline constexpr usz init_path_capacity = 256;

    enum class init_option_error : u8 {
        none,
        missing_path,
        duplicate,
        invalid_path,
        path_too_long,
    };

    struct init_selection {
        char              path[init_path_capacity]{};
        init_option_error error = init_option_error::none;
    };

    init_selection select_init(const char* command_line);

    /// Whether console output keeps mirroring to the previous backend (the
    /// serial line) after a graphical console takes over.  Mirrored writes to
    /// a slow serial port throttle the whole console, so the boot command
    /// line can carry `--console-mirror=off` to turn them off.  Defaults to
    /// true; `--console-mirror=on` is also accepted.
    bool console_mirror_enabled(const char* command_line);
} // namespace astia::boot
