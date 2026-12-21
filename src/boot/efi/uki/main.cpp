// Astia UKI stub.
//
// The stub is loaded by firmware as a PE32+ EFI application.  It announces
// itself on the firmware console and COM1, then hands control to the loader
// (loader.cpp), which loads the embedded kernel and jumps into it.

#include "efi.hpp"
#include "loader.hpp"
#include "serial.hpp"

namespace efi = astia::efi;

namespace {
    void console_write(efi::system_table* system_table, const char* text) {
        if (system_table == nullptr || system_table->con_out == nullptr)
            return;

        constexpr unsigned int capacity = 128;

        efi::char16 line[capacity];

        unsigned int index = 0;

        for (; *text != '\0' && index + 2 < capacity; ++text) {
            line[index++] = static_cast<unsigned char>(*text) == '\n'
                                ? u'\r'
                                : static_cast<efi::char16>(*text);

            if (line[index - 1] == u'\r')
                line[index++] = u'\n';
        }

        line[index] = u'\0';

        system_table->con_out->output_string(system_table->con_out, line);
    }
} // namespace

extern "C" efi::status efi_main(efi::handle image, efi::system_table* system_table) {
    astia::uki::serial_init();
    astia::uki::serial_write("Astia UKI: EFI application entered\r\n");
    console_write(system_table, "Astia UKI: EFI application entered\n");

    if (!astia::uki::boot_kernel(image, system_table))
        return efi::load_error;

    return efi::success;
}
