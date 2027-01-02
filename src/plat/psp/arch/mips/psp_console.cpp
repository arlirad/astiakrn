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
                fb::putc(static_cast<char>(byte));

                return true;
            }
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
