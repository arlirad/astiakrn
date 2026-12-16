#include "ns16550.hpp"

#include <astia/core/endian.hpp>

#include "board.hpp"

namespace astia::plat::mips_malta {
    namespace {
        // Register offsets with regshift=3 (register index * 8).
        constexpr u32 data_register             = 0x00;
        constexpr u32 interrupt_enable_register = 0x08;
        constexpr u32 fifo_control_register     = 0x10;
        constexpr u32 line_control_register     = 0x18;
        constexpr u32 modem_control_register    = 0x20;
        constexpr u32 line_status_register      = 0x28;
        constexpr u32 scratch_register          = 0x38;

        constexpr u32 line_status_transmit_empty = 1u << 5;
        constexpr u32 transmit_spin_limit        = 1u << 20;

        constexpr u32 lcr_divisor_latch         = 0x80u;
        constexpr u32 lcr_eight_bits            = 0x03u;
        constexpr u32 fcr_enable_clear_fifos    = 0xc7u;
        constexpr u32 mcr_data_terminal_ready   = 0x03u;
        constexpr u32 divisor_low               = 1;
        constexpr u32 divisor_high              = 0;
        constexpr u32 probe_marker              = 0x5a;
        constexpr u32 max_hex_digits            = 16;

        constexpr char hex_digit(u32 value) {
            return static_cast<char>(value < 10 ? '0' + value : 'a' + (value - 10));
        }

        // The FPGA UART requires full 32-bit MMIO accesses; the wire-order
        // wrapper keeps the byte lane explicit on this big-endian machine.
        u32 read_register(u64 base, u32 offset) {
            const u32 raw = *reinterpret_cast<const volatile u32*>(base + offset);

            return core::be<u32>::load(&raw);
        }

        void write_register(u64 base, u32 offset, u32 value) {
            u32 raw = 0;

            core::be<u32> wire{value};
            wire.store(&raw);

            *reinterpret_cast<volatile u32*>(base + offset) = raw;
        }

        bool probe_base(u64 base) {
            write_register(base, scratch_register, probe_marker);

            return read_register(base, scratch_register) == probe_marker;
        }
    } // namespace

    ns16550_uart::ns16550_uart(u64 base) : base_(base), verified_(false) {}

    ns16550_uart ns16550_uart::probe() {
        if (probe_base(uart_kseg1_base)) {
            ns16550_uart uart{uart_kseg1_base};
            uart.verified_ = true;
            return uart;
        }

        if (probe_base(uart_kseg0_base)) {
            ns16550_uart uart{uart_kseg0_base};
            uart.verified_ = true;
            return uart;
        }

        return ns16550_uart{uart_kseg1_base};
    }

    bool ns16550_uart::verified() const {
        return verified_;
    }

    u64 ns16550_uart::base() const {
        return base_;
    }

    void ns16550_uart::initialize() const {
        write_register(base_, interrupt_enable_register, 0);
        write_register(base_, line_control_register,
                       lcr_divisor_latch | lcr_eight_bits);
        // QEMU's chardev ignores the baud divisor; a real board needs the
        // UART input clock to derive this divisor.
        write_register(base_, data_register, divisor_low);
        write_register(base_, interrupt_enable_register, divisor_high);
        write_register(base_, line_control_register, lcr_eight_bits);
        write_register(base_, fifo_control_register, fcr_enable_clear_fifos);
        write_register(base_, modem_control_register, mcr_data_terminal_ready);
    }

    void ns16550_uart::write_char(char value) const {
        u32 spins = 0;

        while ((read_register(base_, line_status_register) &
                line_status_transmit_empty) == 0 &&
               spins < transmit_spin_limit) {
            spins = spins + 1;
        }

        if (spins == transmit_spin_limit)
            return;

        write_register(base_, data_register, static_cast<u8>(value));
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

    u32 ns16550_uart::read_lsr() const {
        return read_register(base_, line_status_register);
    }
} // namespace astia::plat::mips_malta
