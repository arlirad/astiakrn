#include "generic_console.hpp"

#include "arch/ppc64/console.hpp"

namespace astia::plat::pseries {
    namespace {
        class virtual_terminal_backend final : public astia::dev::console_backend {
            public:
            bool write_byte(astia::u8 byte) override {
                output_.write_byte(byte);

                return true;
            }

            private:
            console output_{0};
        };
    } // namespace

    astia::dev::console_backend* serial_console_backend() {
        // Function-local so the vtable is installed on first use: the generic
        // kernel does not run C++ static constructors from .init_array.
        static virtual_terminal_backend backend{};

        return &backend;
    }
} // namespace astia::plat::pseries
