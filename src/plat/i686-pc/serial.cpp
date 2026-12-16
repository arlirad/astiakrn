#include "serial.hpp"

#include "board.hpp"

namespace astia::plat::i686_pc {
    namespace {
        // 16550 register offsets from the port base.
        constexpr u16 reg_data = 0; // RBR (r) / THR (w) / DLL (DLAB on)
        constexpr u16 reg_ier  = 1; // IER / DLM (DLAB on)
        constexpr u16 reg_fcr  = 2;
        constexpr u16 reg_lcr  = 3;
        constexpr u16 reg_mcr  = 4;
        constexpr u16 reg_lsr  = 5;

        constexpr u8 lsr_thre = 0x20;

        constexpr u8 lcr_dlab = 0x80;
        constexpr u8 lcr_8n1  = 0x03;

        constexpr u8 fcr_enable_and_clear = 0xC7; // FIFOs on, cleared, 14-byte trigger
        constexpr u8 mcr_dtr_rts          = 0x03;

        constexpr u32 max_hex_digits = 16;

        // QEMU answers THR instantly and real hardware shifts a byte in
        // well under a millisecond at 115200; the cap fires only on a dead
        // port, where losing a console byte beats wedging the boot.
        constexpr u32 transmit_spin_limit = 1u << 20;

        void outb(u16 port, u8 value) {
            asm volatile("outb %0, %1" : : "a"(value), "Nd"(port) : "memory");
        }

        u8 inb(u16 port) {
            u8 value = 0;

            asm volatile("inb %1, %0" : "=a"(value) : "Nd"(port) : "memory");

            return value;
        }

        constexpr char hex_digit(u32 value) {
            return static_cast<char>(value < 10 ? '0' + value : 'a' + (value - 10));
        }
    } // namespace

    void serial_16550::initialize(u32 baud_rate) const {
        const u32 rate    = baud_rate == 0 ? 115200 : baud_rate;
        const u32 divisor = com1_clock / (16 * rate);

        outb(base_ + reg_ier, 0x00);    // no interrupts: polled console
        outb(base_ + reg_lcr, lcr_dlab);
        outb(base_ + reg_data, static_cast<u8>(divisor & 0xFF));
        outb(base_ + reg_ier, static_cast<u8>((divisor >> 8) & 0xFF));
        outb(base_ + reg_lcr, lcr_8n1);
        outb(base_ + reg_fcr, fcr_enable_and_clear);
        outb(base_ + reg_mcr, mcr_dtr_rts);
    }

    void serial_16550::write_char(char value) const {
        u32 spins = 0;

        while ((inb(base_ + reg_lsr) & lsr_thre) == 0 && spins < transmit_spin_limit) {
            ++spins;
        }

        if (spins == transmit_spin_limit)
            return;

        outb(base_ + reg_data, static_cast<u8>(value));
    }

    void serial_16550::write(const char* text) const {
        while (*text != '\0') {
            write_char(*text++);
        }
    }

    void serial_16550::write_line(const char* text) const {
        write(text);
        write_char('\n');
    }

    void serial_16550::write_hex(u64 value, u32 digits) const {
        if (digits > max_hex_digits)
            digits = max_hex_digits;

        for (u32 index = 0; index < digits; ++index) {
            const u32 shift = (digits - 1 - index) * 4;

            write_char(hex_digit(static_cast<u32>((value >> shift) & 0xF)));
        }
    }

    u8 serial_16550::read_flags() const {
        return inb(base_ + reg_lsr);
    }
} // namespace astia::plat::i686_pc
