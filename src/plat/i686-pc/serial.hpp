#pragma once

#include <astia/common.hpp>

// Polled 16550 UART console.  Same surface as the other 32-bit port's
// PL011 helper (initialize/write/write_line/write_hex/read_flags) so the
// boot stage reads the same on every architecture; the register set is the
// classic PC COM1 one.  No interrupts: the early stage prints with the
// interrupt gate closed, so transmit is a bounded THRE poll.

namespace astia::plat::i686_pc {
    class serial_16550 {
        public:
        explicit constexpr serial_16550(u16 base) : base_(base) {}

        /// FIFOs on, 8N1, divisor for `baud_rate` at the PC crystal clock,
        /// DTR/RTS asserted, interrupts masked.
        void initialize(u32 baud_rate = 115200) const;

        void write_char(char value) const;
        void write(const char* text) const;
        void write_line(const char* text) const;

        /// Lower-case hex, zero-padded to `digits` (max 16), high digit
        /// first.
        void write_hex(u64 value, u32 digits) const;

        /// Line status register (LSR): bit 5 = transmit holding empty.
        u8 read_flags() const;

        private:
        u16 base_;
    };
} // namespace astia::plat::i686_pc
