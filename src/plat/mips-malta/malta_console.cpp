#include "malta_console.hpp"

#include "dev/console.hpp"
#include "malta_uart.hpp"

namespace astia::plat::mips_malta {
    namespace {
        class malta_console_backend final : public astia::dev::console_backend {
            public:
            malta_console_backend() : uart_(malta_console::probe()) {
                uart_.initialize();
            }

            bool write_byte(astia::u8 byte) override {
                if (byte == 0)
                    return true;

                const char text[2] = {static_cast<char>(byte), '\0'};

                uart_.write(text);

                return true;
            }

            private:
            malta_console uart_;
        };

        malta_console_backend& backend() {
            // Function-local: the kernel runs no global constructors, so a
            // namespace-scope instance would have a null vtable.  The local
            // static is constructed on first use (guarded, -fno-threadsafe-
            // statics makes the guard a plain flag).
            static malta_console_backend instance;

            return instance;
        }
    } // namespace

    astia::dev::console_backend* console_backend() {
        return &backend();
    }
} // namespace astia::plat::mips_malta
