#include "sun4i_uart.hpp"

namespace astia::plat::sun4i {
    namespace {
        // 16550 register offsets; the A10 maps each register as one 32-bit
        // word (regshift 2), so the byte offsets below are already in bytes.
        constexpr u32 transmit_register = 0x00;
        constexpr u32 interrupt_enable  = 0x04;
        constexpr u32 fifo_control      = 0x08;
        constexpr u32 line_control      = 0x0c;
        constexpr u32 modem_control     = 0x10;
        constexpr u32 line_status       = 0x14;

        constexpr u32 divisor_latch_access      = 0x80;
        constexpr u32 line_eight_bits_no_parity = 0x03;
        constexpr u32 fifo_enable_and_clear     = 0x07;
        constexpr u32 modem_dtr_rts             = 0x03;

        constexpr u32 line_transmit_empty = 1u << 5;
        constexpr u32 max_hex_digits      = 16;
        constexpr u32 transmit_spin_limit = 1u << 20;
        constexpr u32 default_divisor     = 13; // 115200 at 24 MHz

        constexpr char hex_digit(u32 value) {
            return static_cast<char>(value < 10 ? '0' + value : 'a' + (value - 10));
        }
    } // namespace

    void sun4i_uart::initialize(u32 clock_hz, u32 baud_rate) const {
        *reinterpret_cast<volatile u32*>(base_ + interrupt_enable) = 0;

        auto* line = reinterpret_cast<volatile u32*>(base_ + line_control);

        *line = divisor_latch_access;

        const u32 divisor = (clock_hz != 0 && baud_rate != 0)
                                ? clock_hz / (16u * baud_rate)
                                : default_divisor;

        *reinterpret_cast<volatile u32*>(base_ + transmit_register) = divisor & 0xffu;
        *reinterpret_cast<volatile u32*>(base_ + interrupt_enable) =
            (divisor >> 8) & 0xffu;

        *line = line_eight_bits_no_parity;

        *reinterpret_cast<volatile u32*>(base_ + fifo_control)  = fifo_enable_and_clear;
        *reinterpret_cast<volatile u32*>(base_ + modem_control) = modem_dtr_rts;
    }

    bool sun4i_uart::write_byte(u8 value) const {
        auto* flags = reinterpret_cast<volatile u32*>(base_ + line_status);

        u32 spins = 0;

        while ((*flags & line_transmit_empty) == 0 && spins < transmit_spin_limit) {
            ++spins;
        }

        if (spins == transmit_spin_limit)
            return false;

        *reinterpret_cast<volatile u32*>(base_ + transmit_register) =
            static_cast<u32>(value);

        return true;
    }

    void sun4i_uart::write(const char* text) const {
        while (*text != '\0') {
            (void) write_byte(static_cast<u8>(*text++));
        }
    }

    void sun4i_uart::write_line(const char* text) const {
        write(text);
        (void) write_byte(static_cast<u8>('\n'));
    }

    void sun4i_uart::write_hex(u64 value, u32 digits) const {
        if (digits > max_hex_digits)
            digits = max_hex_digits;

        for (u32 index = 0; index < digits; ++index) {
            const u32 shift = (digits - 1 - index) * 4;

            (void) write_byte(
                static_cast<u8>(hex_digit(static_cast<u32>((value >> shift) & 0xfULL))));
        }
    }

    u32 sun4i_uart::read_flags() const {
        return *reinterpret_cast<volatile const u32*>(base_ + line_status);
    }
} // namespace astia::plat::sun4i
