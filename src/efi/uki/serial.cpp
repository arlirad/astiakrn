// COM1 helpers for the UKI stub; see serial.hpp for why output is direct.

#include "serial.hpp"

namespace astia::uki {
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

        void write_char(char value) {
            while ((inb(com1_port + 5) & 0x20) == 0) {
            }

            outb(com1_port, static_cast<unsigned char>(value));
        }
    } // namespace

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
            write_char(*text);
        }
    }

    void serial_write_hex(unsigned long long value) {
        constexpr char digits[] = "0123456789abcdef";

        serial_write("0x");

        for (int shift = 60; shift >= 0; shift -= 4) {
            write_char(digits[(value >> shift) & 0xf]);
        }
    }

    void serial_write_dec(unsigned long long value) {
        char         buffer[20];
        unsigned int length = 0;

        do {
            buffer[length++] = static_cast<char>('0' + value % 10);
            value /= 10;
        } while (value != 0);

        while (length != 0) {
            write_char(buffer[--length]);
        }
    }
} // namespace astia::uki
