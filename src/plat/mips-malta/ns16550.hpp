#pragma once

#include <astia/common.hpp>

namespace astia::plat::mips_malta {
    /// 32-bit MMIO NS16550-compatible UART behind the Malta FPGA, with an
    /// 8-byte register stride (regshift=3).
    class ns16550_uart final {
        public:
        explicit ns16550_uart(u64 base);

        /// Probe both candidate windows with the scratch register and return
        /// the first one that reads back the marker.  When neither does, the
        /// KSEG1 window is returned with verified() == false.
        static ns16550_uart probe();

        bool verified() const;
        u64  base() const;

        void initialize() const;

        void write(const char* text) const;
        void write_line(const char* text) const;
        void write_hex(u64 value, u32 digits) const;

        u32 read_lsr() const;

        private:
        void write_char(char value) const;

        u64  base_;
        bool verified_;
    };
} // namespace astia::plat::mips_malta
