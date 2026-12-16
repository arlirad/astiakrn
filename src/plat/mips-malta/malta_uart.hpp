#pragma once

#include <astia/common.hpp>
#include <astia/hw/uart16550.hpp>

namespace astia::plat::mips_malta {
    /// Malta FPGA NS16550-compatible console.
    ///
    /// The FPGA UART is wired with an 8-byte register stride (regshift 3) and
    /// is accessed with full 32-bit MMIO operations; the character travels in
    /// the low byte lane.  The shared astia::hw::uart16550 driver owns the
    /// register block, this class only probes which KSEG window answers and
    /// forwards the console calls.
    class malta_console final {
        public:
        explicit malta_console(u64 base, bool verified = true)
            : uart_{base, register_shift, astia::hw::uart_access::mmio_word32},
              base_(base), verified_(verified) {}

        /// Probe the KSEG1 then KSEG0 window with the scratch register and
        /// return the first one that reads back the marker.  When neither
        /// does, the KSEG1 window is returned with verified() == false.
        static malta_console probe();

        bool verified() const {
            return verified_;
        }

        u64 base() const {
            return base_;
        }

        void initialize() const;

        void write(const char* text) const;
        void write_line(const char* text) const;
        void write_hex(u64 value, u32 digits) const;

        u32 read_lsr() const;

        /// Register index to byte offset shift of the Malta FPGA UART.
        static constexpr u32 register_shift = 3;

        private:
        astia::hw::uart16550 uart_;
        u64                  base_;
        bool                 verified_;
    };
} // namespace astia::plat::mips_malta
