#include "malta_uart.hpp"

#include "board.hpp"

namespace astia::plat::mips_malta {
    namespace {
        constexpr u32 scratch_index  = 7;
        constexpr u32 scratch_offset = scratch_index << malta_console::register_shift;
        constexpr u32 probe_marker   = 0x5a;

        // The FPGA UART is a native-endian 32-bit device; malta is big-endian
        // and the CPU performs the same native 32-bit access, so no byte swap
        // is needed beyond what the bus already does.
        u32 read_word(u64 base, u32 offset) {
            return *reinterpret_cast<volatile u32*>(base + offset);
        }

        void write_word(u64 base, u32 offset, u32 value) {
            *reinterpret_cast<volatile u32*>(base + offset) = value;
        }

        bool probe_base(u64 base) {
            write_word(base, scratch_offset, probe_marker);

            return read_word(base, scratch_offset) == probe_marker;
        }
    } // namespace

    malta_console malta_console::probe() {
        if (probe_base(uart_kseg1_base))
            return malta_console{uart_kseg1_base, true};

        if (probe_base(uart_kseg0_base))
            return malta_console{uart_kseg0_base, true};

        return malta_console{uart_kseg1_base, false};
    }

    void malta_console::initialize() const {
        // A clock of zero skips the baud divisor programming: QEMU's chardev
        // ignores it and the firmware already configured the line rate.
        uart_.initialize(0);
    }

    void malta_console::write(const char* text) const {
        uart_.write(text);
    }

    void malta_console::write_line(const char* text) const {
        uart_.write_line(text);
    }

    void malta_console::write_hex(u64 value, u32 digits) const {
        uart_.write_hex(value, digits);
    }

    u32 malta_console::read_lsr() const {
        return uart_.read_line_status();
    }
} // namespace astia::plat::mips_malta
