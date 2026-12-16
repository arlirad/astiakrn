#include "console.hpp"

#include "hcall.hpp"

namespace astia::plat::pseries {
    void console::write(const char* text) const {
        if (text == nullptr)
            return;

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

    void console::write_line(const char* text) const {
        write(text);
        write("\n");
    }

    void console::write_hex(u64 value, u32 digits) const {        static constexpr char hex_digits[] = "0123456789abcdef";

        if (digits > 16)
            digits = 16;

        for (u32 index = digits; index > 0; --index) {
            const u32 shift = (index - 1) * 4;
            const char digit = hex_digits[(value >> shift) & 0xfu];
            char text[2] = {digit, '\0'};

            write(text);
        }
    }

    bool console::probe() {
        if (put_term_char(termno_, nullptr, 0) == h_success)
            return true;

        if (termno_ == 0)
            return false;

        termno_ = 0;

        return put_term_char(termno_, nullptr, 0) == h_success;
    }
} // namespace astia::plat::pseries
