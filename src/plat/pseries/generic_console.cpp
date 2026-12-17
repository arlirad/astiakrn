#include "generic_console.hpp"

#include "console.hpp"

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

        virtual_terminal_backend backend{};
    } // namespace

    astia::dev::console_backend* serial_console_backend() {
        return &backend;
    }
} // namespace astia::plat::pseries
