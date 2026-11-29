// Astia UKI stub.
//
// First milestone: a PE32+ EFI application that firmware can load and run.
// It announces itself on both the firmware console and COM1, then returns to
// the boot manager.  Loading the kernel image, building boot_info and leaving
// boot services come next.

#include "efi.hpp"

namespace efi = astia::efi;

namespace {
    constexpr unsigned short com1_port = 0x3f8;

    inline void outb(unsigned short port, unsigned char value) {
        __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port));
    }

    inline unsigned char inb(unsigned short port) {
        unsigned char value;

        __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port));

        return value;
    }

    // The stub writes to COM1 as well as ConOut: a serial reader then sees
    // the banner even when the firmware console is a GOP framebuffer.
    void serial_init() {
        outb(com1_port + 1, 0x00); // disable interrupts
        outb(com1_port + 3, 0x80); // enable DLAB
        outb(com1_port + 0, 0x01); // divisor low: 115200 baud
        outb(com1_port + 1, 0x00); // divisor high
        outb(com1_port + 3, 0x03); // 8 data bits, no parity, one stop bit
        outb(com1_port + 2, 0xc7); // FIFO on, cleared, 14-byte threshold
        outb(com1_port + 4, 0x0b); // DTR, RTS, OUT2
    }

    void serial_write(const char* text) {
        for (; *text != '\0'; ++text) {
            while ((inb(com1_port + 5) & 0x20) == 0) {
            }

            outb(com1_port, static_cast<unsigned char>(*text));
        }
    }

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

extern "C" efi::status efi_main(efi::handle, efi::system_table* system_table) {
    serial_init();
    serial_write("Astia UKI: EFI application entered\r\n");
    console_write(system_table, "Astia UKI: EFI application entered\n");

    return efi::success;
}
