#pragma once

#include <astia/common.hpp>

// Early sun4u console.  The NS16550A on the ebus is reached through the same
// MMU-bypass ASI the firmware uses (physical address, non-cacheable,
// side-effect ordering), so it works before the port has any mapping of its
// own.
namespace astia::arch::sparc64::serial {
    void initialize();

    void write(char value);
    void write(const char* text);
    void write_hex(astia::u64 value, astia::u32 digits = 16);
    void write_line(const char* text);

    /// Line status register of the console UART (0x60 when the transmitter
    /// is empty and idle).
    [[nodiscard]] astia::u8 line_status();
} // namespace astia::arch::sparc64::serial
