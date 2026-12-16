#pragma once

#include <astia/common.hpp>

// Polled Zilog 8530 (ESCC) ttya console for the sun4m stage.
//
// QEMU maps the serial ESCC in an 8-byte window.  With it_shift = 1 and the
// default bit_swap = false (hw/char/escc.c), address bit 1 selects control
// (0) or data (1) and address bit 2 selects channel B (0) or A (1); ttya is
// channel A, so control is base + 4 and data is base + 6.
namespace astia::plat::sparc_sun4m {
    class escc_console {
        public:
        explicit escc_console(u32 base);

        void write(char character);
        void write(const char* text);
        void write_line(const char* text);
        void write_hex(u32 value, u32 digits);

        /// Raw read of the channel A control register (RR0 when the write
        /// register pointer is zero): bit 2 is "transmitter buffer empty".
        u8 read_status();

        private:
        void wait_transmit_ready();

        u32 base_;
    };
} // namespace astia::plat::sparc_sun4m
