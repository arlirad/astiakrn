#pragma once

#include <astia/common.hpp>
#include <astia/input/key.hpp>
#include <astia/mapping.hpp>

namespace astia::ps2 {
    /// Tagged set-2 scan code. The extended flag selects the E0 table.
    struct set2_code {
        u8   value    = 0;
        bool extended = false;
    };
} // namespace astia::ps2

namespace astia {
    /// Set-2 scan code to the input core's common key identity. The table
    /// lives with the decoder in the implementation file.
    template <>
    struct mapper<input::key, ps2::set2_code> {
        static optional<input::key> from(ps2::set2_code code);
    };
} // namespace astia
