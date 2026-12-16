#pragma once

#include <astia/common.hpp>

// Shared NS16550A-compatible UART driver for Astia ports.  The caller owns the
// MMIO base; the driver only programs the standard register block (FIFO, 8N1,
// baud divisor) and polls THR/LSR for output.  It is freestanding and depends
// on nothing but the port's MMIO address space.
namespace astia::hw {
    class uart16550 final {
        public:
        explicit constexpr uart16550(u64 base) : base_(base) {}

        /// Program the UART: 8N1, FIFO enabled, interrupts masked, and the
        /// baud divisors for `clock_hz` (skipped when the clock is unknown).
        void initialize(u32 clock_hz, u32 baud_rate = 115200) const;

        void write(const char* text) const;
        void write_line(const char* text) const;
        void write_hex(u64 value, u32 digits) const;

        /// Read LSR. Usable as a post-paging MMIO read marker.
        u32 read_line_status() const;

        private:
        void write_char(char value) const;

        u64 base_;
    };
} // namespace astia::hw
