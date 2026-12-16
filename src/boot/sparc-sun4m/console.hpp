#pragma once

#include <astia/common.hpp>

// Stage console: the firmware blocking putchar before the port owns the MMU,
// and the ttya ESCC directly afterwards.  Both paths are synchronous and
// allocation-free, so traps may print through the same interface.
namespace astia::boot::sparc::sun4m::console {
    /// Route output through the firmware putchar entry point.
    void use_firmware(u32 putchar_address);

    /// Route output through the ttya ESCC at a physical address.
    void use_escc(u32 escc_base);

    void write(char character);
    void write(const char* text);
    void write_line(const char* text);
    void write_hex(u32 value, u32 digits);
} // namespace astia::boot::sparc::sun4m::console
