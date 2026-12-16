#pragma once

#include <astia/boot.hpp>

namespace astia::boot::mips::malta {
    /// Boot info parsed from the Malta/YAMON handoff; valid for the life of
    /// the kernel.
    const astia::boot::boot_info& info();
} // namespace astia::boot::mips::malta
