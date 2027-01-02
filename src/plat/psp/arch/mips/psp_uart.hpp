#pragma once

#include <astia/common.hpp>

// Polled output on Uart4 plus the jpcsp exit word. No input yet.
namespace astia::plat::psp::uart {
    void putc(char c);
    void write(const char* text);
    void write_line(const char* text);
    void write_hex(u32 value, u32 digits);

    /// Ends a jpcsp run with `code` through the patched Uart4+0x40 word. On
    /// hardware the write goes to an unknown UART register, so only smoke
    /// images call it.
    [[noreturn]] void debug_exit(u32 code);
} // namespace astia::plat::psp::uart
