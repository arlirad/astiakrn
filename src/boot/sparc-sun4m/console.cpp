#include "console.hpp"

#include "arch/sparc/escc.hpp"

namespace astia::boot::sparc::sun4m::console {
    namespace {
        enum class sink { none, firmware, escc };

        sink current_sink    = sink::none;
        u32  current_address = 0;

        void firmware_write(char character) {
            auto putchar_fn =
                reinterpret_cast<void (*)(int)>(static_cast<usz>(current_address));

            putchar_fn(character);
        }

        void escc_write(char character) {
            astia::plat::sparc_sun4m::escc_console console{current_address};

            console.write(character);
        }
    } // namespace

    void use_firmware(u32 putchar_address) {
        current_sink    = sink::firmware;
        current_address = putchar_address;
    }

    void use_escc(u32 escc_base) {
        current_sink    = sink::escc;
        current_address = escc_base;
    }

    void write(char character) {
        switch (current_sink) {
        case sink::firmware:
            firmware_write(character);
            break;
        case sink::escc:
            escc_write(character);
            break;
        case sink::none:
            break;
        }
    }

    void write(const char* text) {
        while (*text != '\0') {
            write(*text++);
        }
    }

    void write_line(const char* text) {
        write(text);
        write('\n');
    }

    void write_hex(u32 value, u32 digits) {
        for (u32 index = digits; index > 0; --index) {
            const u32 nibble = (value >> ((index - 1) * 4)) & 0xf;

            write(static_cast<char>(nibble < 10 ? '0' + nibble : 'a' + nibble - 10));
        }
    }
} // namespace astia::boot::sparc::sun4m::console
