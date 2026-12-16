#include "ns16550.hpp"

namespace astia::plat::riscv64_virt {
    namespace {
        constexpr u64 data_register    = 0x00;
        constexpr u64 interrupt_enable = 0x01;
        constexpr u64 fifo_control     = 0x02;
        constexpr u64 line_control     = 0x03;
        constexpr u64 modem_control    = 0x04;
        constexpr u64 line_status      = 0x05;
        constexpr u64 divisor_low      = 0x00;
        constexpr u64 divisor_high     = 0x01;

        constexpr u8 line_control_divisor_latch = 0x80;
        constexpr u8 line_control_eight_bits    = 0x03;
        constexpr u8 fifo_enable_and_clear      = 0x07;
        constexpr u8 modem_control_ready        = 0x03;
        constexpr u8 line_status_transmit_empty = 0x20;

        constexpr u32 max_hex_digits      = 16;
        constexpr u32 transmit_spin_limit = 1u << 20;

        constexpr char hex_digit(u32 value) {
            return static_cast<char>(value < 10 ? '0' + value : 'a' + (value - 10));
        }

        [[nodiscard]] volatile u8* byte(u64 base, u64 offset) {
            return reinterpret_cast<volatile u8*>(base + offset);
        }
    } // namespace

    void ns16550_uart::initialize(u32 clock_hz, u32 baud_rate) const {
        *byte(base_, interrupt_enable) = 0;

        if (clock_hz != 0 && baud_rate != 0) {
            const u32 divisor = clock_hz / (16u * baud_rate);

            *byte(base_, line_control) = line_control_divisor_latch;
            *byte(base_, divisor_low)  = static_cast<u8>(divisor & 0xff);
            *byte(base_, divisor_high) = static_cast<u8>((divisor >> 8) & 0xff);
        }

        *byte(base_, line_control)  = line_control_eight_bits;
        *byte(base_, fifo_control)  = fifo_enable_and_clear;
        *byte(base_, modem_control) = modem_control_ready;
    }

    void ns16550_uart::write_char(char value) const {
        volatile u8* status = byte(base_, line_status);

        u32 spins = 0;

        while ((*status & line_status_transmit_empty) == 0 &&
               spins < transmit_spin_limit) {
            ++spins;
        }

        if (spins == transmit_spin_limit)
            return;

        *byte(base_, data_register) = static_cast<u8>(value);
    }

    void ns16550_uart::write(const char* text) const {
        while (*text != '\0') {
            write_char(*text++);
        }
    }

    void ns16550_uart::write_line(const char* text) const {
        write(text);
        write_char('\n');
    }

    void ns16550_uart::write_hex(u64 value, u32 digits) const {
        if (digits > max_hex_digits)
            digits = max_hex_digits;

        for (u32 index = 0; index < digits; ++index) {
            const u32 shift = (digits - 1 - index) * 4;

            write_char(hex_digit(static_cast<u32>((value >> shift) & 0xfULL)));
        }
    }

    u32 ns16550_uart::read_line_status() const {
        return *byte(base_, line_status);
    }
} // namespace astia::plat::riscv64_virt
