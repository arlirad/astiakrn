#pragma once

#include <astia/common.hpp>

namespace astia::plat::armv7_virt {
    class pl011_uart final {
        public:
        /// UARTRIS/UARTIMSC/UARTICR bits for the receive and receive-timeout
        /// sources.
        static constexpr u32 receive_interrupt_bits = (1u << 4) | (1u << 6);

        explicit constexpr pl011_uart(u64 base) : base_(base) {}

        /// Program the UART: 8N1 with the FIFO, TX/RX enabled, interrupts
        /// masked, and the baud divisors for `clock_hz` (skipped when the
        /// clock is unknown).  Firmware leaves the PL011 in arbitrary state,
        /// so the console calls this once before the first write.
        void initialize(u32 clock_hz, u32 baud_rate = 115200) const;

        void write(const char* text) const;
        void write_line(const char* text) const;
        void write_hex(u64 value, u32 digits) const;

        /// Read UARTFR. Used as the post-MMU MMIO read marker.
        u32 read_flags() const;

        /// Unmask the receive and receive-timeout interrupts (UARTIMSC).
        void enable_receive_interrupt() const;
        /// Mask them again.  The tty does this when its input ring is full:
        /// leaving the level-sensitive source unmasked would keep the line
        /// asserted while every byte is dropped.
        void disable_receive_interrupt() const;

        /// Raw interrupt status (UARTRIS).
        u32 interrupt_status() const;
        /// Interrupt clear register (UARTICR): clear the given RIS bits.
        void clear_interrupts(u32 mask) const;

        /// True while the receive FIFO holds no byte (UARTFR.RXFE).
        bool receive_empty() const;
        /// Pop one byte from the receive FIFO (UARTDR).
        u8 read_byte() const;

        private:
        void write_char(char value) const;

        u64 base_;
    };
} // namespace astia::plat::armv7_virt
