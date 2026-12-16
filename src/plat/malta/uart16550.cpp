#include "uart16550.hpp"

#include "board.hpp"

namespace astia::plat::malta {
    namespace {
        constexpr u32 data_register             = 0;
        constexpr u32 interrupt_enable_register = 1;
        constexpr u32 fifo_control_register     = 2;
        constexpr u32 line_control_register     = 3;
        constexpr u32 modem_control_register    = 4;
        constexpr u32 line_status_register      = 5;

        constexpr u32 line_status_transmit_holding_empty = 1u << 5;

        constexpr u32 line_control_eight_bits_n_one_stop = 0x03;
        constexpr u32 fifo_control_enable_and_clear      = 0x07;
        constexpr u32 modem_control_data_terminal_ready  = 0x03;

        constexpr u32 transmit_spin_limit = 1u << 20;
        constexpr u32 max_hex_digits      = 16;

        constexpr char hex_digit(u32 value) {
            return static_cast<char>(value < 10 ? '0' + value : 'a' + (value - 10));
        }
    } // namespace

    u32 uart16550::read_register(u32 index) const {
        const auto* address = reinterpret_cast<volatile const u32*>(
            base_ + static_cast<u64>(index) * uart_register_stride);

        return *address;
    }

    void uart16550::write_register(u32 index, u32 value) const {
        auto* address = reinterpret_cast<volatile u32*>(
            base_ + static_cast<u64>(index) * uart_register_stride);

        *address = value;
    }

    void uart16550::initialize() const {
        write_register(interrupt_enable_register, 0);
        write_register(line_control_register, line_control_eight_bits_n_one_stop);
        write_register(fifo_control_register, fifo_control_enable_and_clear);
        write_register(modem_control_register, modem_control_data_terminal_ready);
    }

    void uart16550::write_char(char value) const {
        u32 spins = 0;

        while ((read_register(line_status_register) &
                line_status_transmit_holding_empty) == 0 &&
               spins < transmit_spin_limit) {
            ++spins;
        }

        if (spins == transmit_spin_limit)
            return;

        write_register(data_register, static_cast<u32>(static_cast<u8>(value)));
    }

    void uart16550::write(const char* text) const {
        while (*text != '\0') {
            write_char(*text++);
        }
    }

    void uart16550::write_line(const char* text) const {
        write(text);
        write_char('\n');
    }

    void uart16550::write_hex(u64 value, u32 digits) const {
        if (digits > max_hex_digits)
            digits = max_hex_digits;

        for (u32 index = 0; index < digits; ++index) {
            const u32 shift = (digits - 1 - index) * 4;

            write_char(hex_digit(static_cast<u32>((value >> shift) & 0xfu)));
        }
    }
} // namespace astia::plat::malta
