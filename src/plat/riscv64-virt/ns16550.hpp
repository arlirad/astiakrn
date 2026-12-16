#pragma once

#include <astia/common.hpp>

// NS16550A-compatible UART (the QEMU virt console at 0x10000000) for the
// RISC-V bring-up stage.
namespace astia::plat::riscv64_virt {
    class ns16550_uart final {
        public:
        explicit constexpr ns16550_uart(u64 base) : base_(base) {}

        /// Program the UART: 8N1, FIFO enabled, interrupts masked, and the
        /// baud divisors for `clock_hz` (skipped when the clock is unknown).
        void initialize(u32 clock_hz, u32 baud_rate = 115200) const;

        void write(const char* text) const;
        void write_line(const char* text) const;
        void write_hex(u64 value, u32 digits) const;

        /// Read LSR. Used as the post-paging MMIO read marker.
        u32 read_line_status() const;

        private:
        void write_char(char value) const;

        u64 base_;
    };
} // namespace astia::plat::riscv64_virt
