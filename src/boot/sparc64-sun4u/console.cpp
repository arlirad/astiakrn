#include "../../dev/console.hpp"

#include "serial.hpp"

namespace astia::boot::sparc64::sun4u {
    namespace {
        class serial_console_backend final : public astia::dev::console_backend {
            public:
            bool write_byte(astia::u8 byte) override {
                astia::arch::sparc64::serial::write(static_cast<char>(byte));

                return true;
            }
        };

        serial_console_backend backend{};
    } // namespace

    astia::dev::console_backend* serial_console_backend() {
        return &backend;
    }

    // Register the sun4u serial line as the diagnostic console before the
    // generic graph starts, so its log records reach the QEMU serial output.
    void register_serial_console() {
        (void) astia::dev::register_console("/dev/ttyS0", &backend);
    }
} // namespace astia::boot::sparc64::sun4u
