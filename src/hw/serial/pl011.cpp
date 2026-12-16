#include "pl011.hpp"

#include <astia/hw/regs.hpp>

namespace astia::hw::pl011 {
    namespace {
        // The PL011 register block is accessed as 32-bit words.  Both ARM
        // ports are little-endian; a big-endian consumer would supply its own
        // wire type instead of core::le.
        constexpr u32 data_register             = 0x00;
        constexpr u32 integer_baud_register     = 0x24;
        constexpr u32 fractional_baud_register  = 0x28;
        constexpr u32 line_control_register     = 0x2c;
        constexpr u32 control_register          = 0x30;
        constexpr u32 interrupt_mask_register   = 0x38;
        constexpr u32 interrupt_status_register = 0x3c;
        constexpr u32 interrupt_clear_register  = 0x44;
        constexpr u32 flags_register            = 0x18;
        constexpr u32 transmit_full             = 1u << 5;
        constexpr u32 receive_fifo_empty        = 1u << 4;
        constexpr u32 receive_interrupt_mask    = pl011_uart::receive_interrupt_bits;
        constexpr u32 max_hex_digits            = 16;
        constexpr u32 control_enable            = 1u << 0;
        constexpr u32 control_transmit_enable   = 1u << 8;
        constexpr u32 control_receive_enable    = 1u << 9;
        constexpr u32 line_eight_bits_fifo      = (3u << 5) | (1u << 4);
        constexpr u32 interrupt_mask_all        = 0x7ffu;
        constexpr u32 transmit_spin_limit       = 1u << 20;

        constexpr char hex_digit(u32 value) {
            return static_cast<char>(value < 10 ? '0' + value : 'a' + (value - 10));
        }
    } // namespace

    void pl011_uart::initialize(u32 clock_hz, u32 baud_rate) const {
        auto* control = reinterpret_cast<volatile u32*>(base_ + control_register);

        *control = 0;

        auto* interrupts =
            reinterpret_cast<volatile u32*>(base_ + interrupt_mask_register);

        *interrupts = 0;

        auto* clear = reinterpret_cast<volatile u32*>(base_ + interrupt_clear_register);

        *clear = interrupt_mask_all;

        if (clock_hz != 0 && baud_rate != 0) {
            u64       divider = static_cast<u64>(clock_hz) / (16ull * baud_rate);
            const u64 remainder =
                static_cast<u64>(clock_hz) - divider * 16ull * baud_rate;
            u64 fraction = (remainder * 64ull + 8ull * baud_rate) / (16ull * baud_rate);

            // FBRD is six bits: a rounded 64 carries into the integer divisor.
            if (fraction >= 64) {
                fraction = 0;

                ++divider;
            }

            *reinterpret_cast<volatile u32*>(base_ + integer_baud_register) =
                static_cast<u32>(divider);
            *reinterpret_cast<volatile u32*>(base_ + fractional_baud_register) =
                static_cast<u32>(fraction);
        }

        *reinterpret_cast<volatile u32*>(base_ + line_control_register) =
            line_eight_bits_fifo;

        *control = control_enable | control_transmit_enable | control_receive_enable;
    }

    void pl011_uart::write_char(char value) const {
        (void) write_byte(static_cast<u8>(value));
    }

    bool pl011_uart::write_byte(u8 value) const {
        regs registers{reinterpret_cast<volatile void*>(base_)};

        if (!registers.ref(reg<flags_register, core::le<u32>>{})
                 .wait_while(transmit_full, transmit_spin_limit))
            return false;

        registers.ref(reg<data_register, core::le<u32>>{}) = static_cast<u32>(value);

        return true;
    }

    void pl011_uart::write(const char* text) const {
        while (*text != '\0') {
            write_char(*text++);
        }
    }

    void pl011_uart::write_line(const char* text) const {
        write(text);
        write_char('\n');
    }

    void pl011_uart::write_hex(u64 value, u32 digits) const {
        if (digits > max_hex_digits)
            digits = max_hex_digits;

        for (u32 index = 0; index < digits; ++index) {
            const u32 shift = (digits - 1 - index) * 4;

            write_char(hex_digit(static_cast<u32>((value >> shift) & 0xfULL)));
        }
    }

    u32 pl011_uart::read_flags() const {
        const auto* flags = reinterpret_cast<volatile const u32*>(base_ + flags_register);

        return *flags;
    }

    void pl011_uart::enable_receive_interrupt() const {
        auto* mask = reinterpret_cast<volatile u32*>(base_ + interrupt_mask_register);

        *mask |= receive_interrupt_mask;
    }

    void pl011_uart::disable_receive_interrupt() const {
        auto* mask = reinterpret_cast<volatile u32*>(base_ + interrupt_mask_register);

        *mask &= ~receive_interrupt_mask;
    }

    u32 pl011_uart::interrupt_status() const {
        const auto* status =
            reinterpret_cast<volatile const u32*>(base_ + interrupt_status_register);

        return *status;
    }

    void pl011_uart::clear_interrupts(u32 mask) const {
        auto* clear = reinterpret_cast<volatile u32*>(base_ + interrupt_clear_register);

        *clear = mask;
    }

    bool pl011_uart::receive_empty() const {
        return (read_flags() & receive_fifo_empty) != 0;
    }

    u8 pl011_uart::read_byte() const {
        const auto* data = reinterpret_cast<volatile const u32*>(base_ + data_register);

        return static_cast<u8>(*data);
    }
} // namespace astia::hw::pl011
