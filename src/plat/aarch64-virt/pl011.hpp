#pragma once

#include <astia/common.hpp>

namespace astia::plat::aarch64_virt {
    class pl011_uart final {
        public:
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

        private:
        void write_char(char value) const;

        u64 base_;
    };
} // namespace astia::plat::aarch64_virt
