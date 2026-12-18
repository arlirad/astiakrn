#include "serial.hpp"

#include "board.hpp"

namespace astia::arch::sparc64::serial {
    namespace {
        constexpr astia::u64 base = astia::plat::sparc64_sun4u::serial_base;

        constexpr astia::u64 data_offset          = 0;
        constexpr astia::u64 line_status_offset   = 5;
        constexpr astia::u64 fifo_control_offset  = 2;
        constexpr astia::u64 line_control_offset  = 3;
        constexpr astia::u64 modem_control_offset = 4;

        constexpr astia::u8 line_status_transmit_empty = 0x20;

        constexpr astia::u8 fifo_enable_and_clear   = 0x07;
        constexpr astia::u8 line_control_eight_bits = 0x03;
        constexpr astia::u8 modem_control_ready     = 0x03;

        /// ASI_PHYS_BYPASS_EC_E: physical address, non-cacheable, E-bit.
        constexpr astia::u32 bypass_asi = 0x15;

        [[nodiscard]] astia::u8 read8(astia::u64 address) {
            astia::u8 value = 0;

            __asm__ volatile("lduba [%1] %2, %0"
                             : "=r"(value)
                             : "r"(address), "i"(bypass_asi)
                             : "memory");

            return value;
        }

        void write8(astia::u64 address, astia::u8 value) {
            __asm__ volatile("stba %0, [%1] %2"
                             :
                             : "r"(value), "r"(address), "i"(bypass_asi)
                             : "memory");
        }

        void wait_transmit() {
            for (astia::u32 spin = 0; spin < 1000000; ++spin) {
                if ((read8(base + line_status_offset) & line_status_transmit_empty) != 0)
                    return;
            }
        }
    } // namespace

    void initialize() {
        write8(base + fifo_control_offset, fifo_enable_and_clear);
        write8(base + line_control_offset, line_control_eight_bits);
        write8(base + modem_control_offset, modem_control_ready);
    }

    void write(char value) {
        wait_transmit();
        write8(base + data_offset, static_cast<astia::u8>(value));
    }

    void write(const char* text) {
        if (text == nullptr)
            return;

        while (*text != '\0') {
            write(*text++);
        }
    }

    void write_hex(astia::u64 value, astia::u32 digits) {
        static constexpr char hex[] = "0123456789abcdef";

        if (digits > 16)
            digits = 16;

        for (astia::u32 remaining = digits; remaining > 0; --remaining) {
            const astia::u32 shift = (remaining - 1) * 4;

            write(hex[(value >> shift) & 0xf]);
        }
    }

    void write_line(const char* text) {
        write(text);
        write('\r');
        write('\n');
    }

    astia::u8 line_status() {
        return read8(base + line_status_offset);
    }
} // namespace astia::arch::sparc64::serial
