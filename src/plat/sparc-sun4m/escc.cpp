#include "escc.hpp"

#include "board.hpp"

namespace astia::plat::sparc_sun4m {
    namespace {
        constexpr u8 status_transmit_empty = 0x04;

        volatile u8* register_at(u32 address) {
            return reinterpret_cast<volatile u8*>(static_cast<usz>(address));
        }
    } // namespace

    escc_console::escc_console(u32 base) : base_(base) {}

    void escc_console::wait_transmit_ready() {
        while ((*register_at(base_ + escc_ttya_control) & status_transmit_empty) == 0) {
        }
    }

    void escc_console::write(char character) {
        wait_transmit_ready();

        *register_at(base_ + escc_ttya_data) = static_cast<u8>(character);
    }

    void escc_console::write(const char* text) {
        while (*text != '\0') {
            write(*text++);
        }
    }

    void escc_console::write_line(const char* text) {
        write(text);
        write('\n');
    }

    void escc_console::write_hex(u32 value, u32 digits) {
        for (u32 index = digits; index > 0; --index) {
            const u32 nibble = (value >> ((index - 1) * 4)) & 0xf;

            write(static_cast<char>(nibble < 10 ? '0' + nibble : 'a' + nibble - 10));
        }
    }

    u8 escc_console::read_status() {
        return *register_at(base_ + escc_ttya_control);
    }
} // namespace astia::plat::sparc_sun4m
