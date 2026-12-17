#include "console.hpp"

#include "hcall.hpp"

namespace astia::plat::pseries {
    console::console(u64 termno) : termno_(termno) {}

    console::console(u64 uart_base, u32 register_shift, u32 io_width, u32 clock_hz)
        : uart_(true), uart_base_(uart_base), uart_shift_(register_shift),
          uart_access_(io_width == 4 ? astia::hw::uart_access::mmio_word32
                                     : astia::hw::uart_access::mmio_byte),
          uart_clock_(clock_hz) {
        uart_driver().initialize(uart_clock_);
    }

    astia::hw::uart16550 console::uart_driver() const {
        return astia::hw::uart16550{uart_base_, uart_shift_, uart_access_};
    }

    void console::write(const char* text) const {
        if (text == nullptr)
            return;

        if (uart_) {
            uart_driver().write(text);

            return;
        }

        while (*text != '\0') {
            char chunk[16];
            u64  count = 0;

            while (count < sizeof chunk && text[count] != '\0') {
                chunk[count] = text[count];

                ++count;
            }

            // A failed console write is not recoverable in this stage: the
            // next marker would be lost and the smoke runner would report a
            // missing line, which is the intended loud failure.
            (void) put_term_char(termno_, chunk, count);

            text += count;
        }
    }

    void console::write_byte(u8 value) const {
        if (uart_) {
            char text[2] = {static_cast<char>(value), '\0'};

            uart_driver().write(text);

            return;
        }

        const char text[1] = {static_cast<char>(value)};

        (void) put_term_char(termno_, text, 1);
    }

    void console::write_line(const char* text) const {
        write(text);
        write("\n");
    }

    void console::write_hex(u64 value, u32 digits) const {
        static constexpr char hex_digits[] = "0123456789abcdef";

        if (digits > 16)
            digits = 16;

        for (u32 index = digits; index > 0; --index) {
            const u32  shift   = (index - 1) * 4;
            const char digit   = hex_digits[(value >> shift) & 0xfu];
            char       text[2] = {digit, '\0'};

            write(text);
        }
    }

    bool console::probe() {
        if (uart_)
            return uart_base_ != 0;

        if (put_term_char(termno_, nullptr, 0) == h_success)
            return true;

        if (termno_ == 0)
            return false;

        termno_ = 0;

        return put_term_char(termno_, nullptr, 0) == h_success;
    }

    u32 console::line_status() const {
        if (!uart_)
            return 0;

        return uart_driver().read_line_status();
    }
} // namespace astia::plat::pseries
