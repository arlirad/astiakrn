#pragma once

#include <astia/boot.hpp>
#include <astia/common.hpp>
#include <astia/span.hpp>

namespace astia::boot::virt {
    /// True when the raw loader pointer starts with the UKI handoff magic.
    bool is_efi_handoff(span<const u8> handoff);

    /// Translate the UKI stub handoff into boot_info.  `handoff` and everything
    /// it points at (the command line) must stay reachable through the early
    /// identity map, described by `memory`, for the duration of the call.
    bool parse_efi_handoff(span<const u8> handoff, span<const u8> memory, boot_info& out);
} // namespace astia::boot::virt
