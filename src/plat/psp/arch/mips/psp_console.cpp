#include "psp_console.hpp"

#include "dev/console.hpp"
#include "psp_fb.hpp"
#include "psp_uart.hpp"

namespace astia::plat::psp {
    namespace {
        class psp_console_backend final : public astia::dev::console_backend {
            public:
            bool write_byte(astia::u8 byte) override {
                if (byte == 0)
                    return true;

                uart::putc(static_cast<char>(byte));

                // The log colours its level tags with ANSI CSI sequences,
                // which the framebuffer font would draw as glyphs.
                if (escape_ == escape_state::csi) {
                    if (byte >= 0x40 && byte <= 0x7e)
                        escape_ = escape_state::none;
                }
                else if (escape_ == escape_state::esc) {
                    escape_ = byte == '[' ? escape_state::csi : escape_state::none;
                }
                else if (byte == 0x1b) {
                    escape_ = escape_state::esc;
                }
                else {
                    fb::putc(static_cast<char>(byte));
                }

                return true;
            }

            private:
            enum class escape_state : astia::u8 { none, esc, csi };

            escape_state escape_ = escape_state::none;
        };

        psp_console_backend& backend() {
            // Function-local: the kernel runs no global constructors.
            static psp_console_backend instance;

            return instance;
        }
    } // namespace

    astia::dev::console_backend* console_backend() {
        return &backend();
    }
} // namespace astia::plat::psp
