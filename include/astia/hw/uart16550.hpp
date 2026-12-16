#pragma once

#include <astia/common.hpp>

// Shared NS16550A-compatible UART driver for Astia ports.  The register access
// policy is a template parameter: MMIO is the default backend, and a port whose
// console is port I/O (x86 COM1) instantiates the same driver with its own
// backend.  The driver only programs the standard register block (FIFO, 8N1,
// baud divisor) and polls THR/LSR for output.
namespace astia::hw {
    /// Register backend for an MMIO byte window.
    struct mmio_registers {
        u64 base = 0;

        explicit constexpr mmio_registers(u64 value) : base(value) {}

        [[nodiscard]] u8 read(u64 offset) const {
            return *reinterpret_cast<volatile u8*>(base + offset);
        }

        void write(u64 offset, u8 value) const {
            *reinterpret_cast<volatile u8*>(base + offset) = value;
        }
    };

#if defined(__i386__) || defined(__x86_64__)
    /// Register backend for x86 port I/O (COM1 is 0x3f8).
    struct port_io_registers {
        u16 base = 0;

        explicit constexpr port_io_registers(u16 value) : base(value) {}

        [[nodiscard]] u8 read(u64 offset) const {
            u8 value = 0;

            __asm__ volatile("inb %1, %0"
                             : "=a"(value)
                             : "Nd"(static_cast<u16>(base + offset)));

            return value;
        }

        void write(u64 offset, u8 value) const {
            __asm__ volatile("outb %0, %1"
                             :
                             : "a"(value), "Nd"(static_cast<u16>(base + offset)));
        }
    };
#endif

    namespace uart_detail {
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
    } // namespace uart_detail

    template <typename Registers = mmio_registers>
    class basic_uart16550 final {
        public:
        explicit constexpr basic_uart16550(Registers registers) : registers_(registers) {}

        explicit constexpr basic_uart16550(u64 base) : registers_(Registers{base}) {}

        /// Program the UART: 8N1, FIFO enabled, interrupts masked, and the
        /// baud divisors for `clock_hz` (skipped when the clock is unknown).
        void initialize(u32 clock_hz, u32 baud_rate = 115200) const {
            registers_.write(uart_detail::interrupt_enable, 0);

            if (clock_hz != 0 && baud_rate != 0) {
                const u32 divisor = clock_hz / (16u * baud_rate);

                registers_.write(uart_detail::line_control,
                                 uart_detail::line_control_divisor_latch);
                registers_.write(uart_detail::divisor_low,
                                 static_cast<u8>(divisor & 0xff));
                registers_.write(uart_detail::divisor_high,
                                 static_cast<u8>((divisor >> 8) & 0xff));
            }

            registers_.write(uart_detail::line_control,
                             uart_detail::line_control_eight_bits);
            registers_.write(uart_detail::fifo_control,
                             uart_detail::fifo_enable_and_clear);
            registers_.write(uart_detail::modem_control,
                             uart_detail::modem_control_ready);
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
            return registers_.read(uart_detail::line_status);
        }

        private:
        void write_char(char value) const {
            u32 spins = 0;

            while ((registers_.read(uart_detail::line_status) &
                    uart_detail::line_status_transmit_empty) == 0 &&
                   spins < uart_detail::transmit_spin_limit) {
                ++spins;
            }

            if (spins == uart_detail::transmit_spin_limit)
                return;

            registers_.write(uart_detail::data_register, static_cast<u8>(value));
        }

        Registers registers_;
    };

    using uart16550 = basic_uart16550<mmio_registers>;
} // namespace astia::hw
