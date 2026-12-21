#pragma once

#include <astia/common.hpp>

// Synchronous trap accounting for the sun4m stage.
namespace astia::boot::sparc::sun4m::exception {
    /// Software traps (trap type 0x80-0xff) handled and returned from.
    u32 software_trap_count();

    /// Trap type of the last software trap handled.
    u32 last_software_trap_type();
} // namespace astia::boot::sparc::sun4m::exception
