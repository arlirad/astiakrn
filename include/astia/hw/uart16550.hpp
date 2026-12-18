#pragma once

#include <astia/common.hpp>

// Shared NS16550A-compatible UART driver for Astia ports.  The register access
// policy covers the three known wiring styles: byte-wide MMIO (default),
// 32-bit MMIO with a register shift (MIPS Malta, regshift 3), and x86 port I/O.
// The driver only programs the standard register block (FIFO, 8N1, baud
// divisor) and polls THR/LSR for output.
namespace astia::hw {
    enum class uart_access : u8 { mmio_byte, mmio_word32, port_byte };

    namespace uart_detail {
        constexpr u32 data_register    = 0;
        constexpr u32 interrupt_enable = 1;
        constexpr u32 fifo_control     = 2;
        constexpr u32 line_control     = 3;
        constexpr u32 modem_control    = 4;
        constexpr u32 line_status      = 5;
        constexpr u32 divisor_low      = 0;
        constexpr u32 divisor_high     = 1;

        constexpr u32 line_control_divisor_latch = 0x80;
        constexpr u32 line_control_eight_bits    = 0x03;
        constexpr u32 fifo_enable_and_clear      = 0x07;
        constexpr u32 modem_control_ready        = 0x03;
        constexpr u32 line_status_transmit_empty = 0x20;

        constexpr u32 max_hex_digits      = 16;
        constexpr u32 transmit_spin_limit = 1u << 20;

        constexpr char hex_digit(u32 value) {
            return static_cast<char>(value < 10 ? '0' + value : 'a' + (value - 10));
        }
    } // namespace uart_detail

    class uart16550 final {
        public:
        explicit constexpr uart16550(u64 base, u32 register_shift = 0,
                                     uart_access access = uart_access::mmio_byte)
            : base_(base), register_shift_(register_shift), access_(access) {}

        /// Program the UART: 8N1, FIFO enabled, interrupts masked, and the
        /// baud divisors for `clock_hz` (skipped when the clock is unknown).
        void initialize(u32 clock_hz, u32 baud_rate = 115200) const {
            write_register(uart_detail::interrupt_enable, 0);

            if (clock_hz != 0 && baud_rate != 0) {
                // Round to the nearest divisor (a truncating divide can give
                // 0, which disables the transmitter) and clamp to the 16-bit
                // latch the UART has.
                const u64 denominator = 16ull * baud_rate;
                u64       divisor =
                    (static_cast<u64>(clock_hz) + denominator / 2) / denominator;

                if (divisor > 0xFFFF)
                    divisor = 0xFFFF;

                // A divisor of 0 stops the transmitter: a clock too slow
                // for the baud rate still needs the shortest divisor.
                if (divisor == 0)
                    divisor = 1;

                write_register(uart_detail::line_control,
                               uart_detail::line_control_divisor_latch);
                write_register(uart_detail::divisor_low,
                               static_cast<u32>(divisor & 0xFF));
                write_register(uart_detail::divisor_high,
                               static_cast<u32>((divisor >> 8) & 0xFF));
            }

            write_register(uart_detail::line_control,
                           uart_detail::line_control_eight_bits);
            write_register(uart_detail::fifo_control, uart_detail::fifo_enable_and_clear);
            write_register(uart_detail::modem_control, uart_detail::modem_control_ready);
        }

        void write(const char* text) const {
            while (*text != '\0') {
                write_char(*text++);
            }
        }

        void write_line(const char* text) const {
            write(text);
            write_char('\n');
        }

        void write_hex(u64 value, u32 digits) const {
            if (digits > uart_detail::max_hex_digits)
                digits = uart_detail::max_hex_digits;

            for (u32 index = 0; index < digits; ++index) {
                const u32 shift = (digits - 1 - index) * 4;

                write_char(
                    uart_detail::hex_digit(static_cast<u32>((value >> shift) & 0xfULL)));
            }
        }

        /// Read LSR. Usable as a post-paging MMIO read marker.
        u32 read_line_status() const {
            return read_register(uart_detail::line_status);
        }

        private:
        u32 read_register(u32 index) const {
            const u64 offset = static_cast<u64>(index) << register_shift_;

            switch (access_) {
            case uart_access::mmio_byte:
                return *reinterpret_cast<volatile u8*>(base_ + offset);
            case uart_access::mmio_word32:
                return *reinterpret_cast<volatile u32*>(base_ + offset);
            case uart_access::port_byte: {
#if defined(__i386__) || defined(__x86_64__)
                u8 value = 0;

                __asm__ volatile("inb %1, %0"
                                 : "=a"(value)
                                 : "Nd"(static_cast<u16>(base_ + offset)));

                return value;
#else
                return 0;
#endif
            }
            }

            return 0;
        }

        void write_register(u32 index, u32 value) const {
            const u64 offset = static_cast<u64>(index) << register_shift_;

            switch (access_) {
            case uart_access::mmio_byte:
                *reinterpret_cast<volatile u8*>(base_ + offset) = static_cast<u8>(value);

                return;
            case uart_access::mmio_word32:
                *reinterpret_cast<volatile u32*>(base_ + offset) = value;

                return;
            case uart_access::port_byte:
#if defined(__i386__) || defined(__x86_64__)
                __asm__ volatile("outb %0, %1"
                                 :
                                 : "a"(static_cast<u8>(value)),
                                   "Nd"(static_cast<u16>(base_ + offset)));
#endif
                return;
            }
        }

        void write_char(char value) const {
            u32 spins = 0;

            while ((read_register(uart_detail::line_status) &
                    uart_detail::line_status_transmit_empty) == 0 &&
                   spins < uart_detail::transmit_spin_limit) {
                ++spins;
            }

            // The transmitter may have become ready exactly at the limit:
            // re-check before dropping the byte.
            if ((read_register(uart_detail::line_status) &
                 uart_detail::line_status_transmit_empty) == 0)
                return;

            write_register(uart_detail::data_register, static_cast<u8>(value));
        }

        u64         base_;
        u32         register_shift_;
        uart_access access_;
    };
} // namespace astia::hw
