#pragma once

#include <astia/common.hpp>

// Polled 16550-compatible console for the Allwinner A10 UART0.
namespace astia::plat::sun4i {
    class sun4i_uart final {
        public:
        explicit constexpr sun4i_uart(u64 base) : base_(base) {}

        /// Program the UART: 8N1, FIFO on, interrupts masked, divisor for
        /// `clock_hz` at `baud_rate`.  Firmware leaves the UART in arbitrary
        /// state, so the console calls this once before the first write.
        void initialize(u32 clock_hz, u32 baud_rate = 115200) const;

        void write(const char* text) const;
        void write_line(const char* text) const;
        void write_hex(u64 value, u32 digits) const;

        /// Read LSR. Used as the post-MMU MMIO read marker and for diagnostics.
        u32 read_flags() const;

        private:
        void write_char(char value) const;

        u64 base_;
    };
} // namespace astia::plat::sun4i
