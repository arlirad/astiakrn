#pragma once

#include <astia/common.hpp>
#include <astia/hw/uart16550.hpp>

// Polled pseries console.  The pseries default is the PAPR virtual terminal
// (H_PUT_TERM_CHAR) exposed at /vdevice/vty; an NS16550-compatible node from
// the device tree is the MMIO fallback and uses the shared UART driver.
namespace astia::plat::pseries {
    class console {
        public:
        explicit console(u64 termno = 0);

        /// NS16550 fallback.  `io_width` selects the byte or 32-bit MMIO
        /// register backend and `register_shift` honours the DTB reg-shift.
        console(u64 uart_base, u32 register_shift, u32 io_width, u32 clock_hz);

        void write(const char* text) const;
        void write_byte(u8 value) const;
        void write_line(const char* text) const;
        void write_hex(u64 value, u32 digits) const;

        /// Verify the terminal number with a zero-length H_PUT_TERM_CHAR.
        /// QEMU pseries accepts the /vdevice/vty reg value and also 0 (the
        /// documented early-debug hack); fall back to 0 when reg is rejected.
        /// For the UART backend this only checks that a base address exists.
        bool probe();

        /// NS16550 line-status read (post-paging MMIO read marker).
        u32 line_status() const;

        u64 termno() const {
            return termno_;
        }

        bool is_uart() const {
            return uart_;
        }

        private:
        astia::hw::uart16550 uart_driver() const;

        u64                    termno_      = 0;
        bool                   uart_        = false;
        u64                    uart_base_   = 0;
        u32                    uart_shift_  = 0;
        astia::hw::uart_access uart_access_ = astia::hw::uart_access::mmio_byte;
        u32                    uart_clock_  = 0;
    };
} // namespace astia::plat::pseries
