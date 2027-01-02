#include "psp_uart.hpp"

#include "board.hpp"

namespace astia::plat::psp::uart {
    void putc(char c) {
        if (c == '\n')
            putc('\r');

        for (u32 spins = 0; spins < 100000; ++spins) {
            if ((read32(uart4_base + uart_status) & uart_status_txfull) == 0)
                break;
        }

        write32(uart4_base + uart_data, static_cast<u8>(c));
    }

    void write(const char* text) {
        while (*text != '\0') {
            putc(*text++);
        }
    }

    void write_line(const char* text) {
        write(text);
        putc('\n');
    }

    void write_hex(u32 value, u32 digits) {
        for (u32 index = digits; index > 0; --index) {
            const u32 nibble = (value >> ((index - 1) * 4)) & 0xF;

            putc(static_cast<char>(nibble < 10 ? '0' + nibble : 'a' + nibble - 10));
        }
    }

    void debug_exit(u32 code) {
        write32(uart4_base + uart_jpcsp_exit, code);

        while (true) {
        }
    }
} // namespace astia::plat::psp::uart
