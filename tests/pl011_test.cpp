#include "serial/pl011.hpp"
#include "support/test.hpp"

namespace {
    using namespace astia;

    constexpr u32 data_register             = 0x00;
    constexpr u32 flags_register            = 0x18;
    constexpr u32 integer_baud_register     = 0x24;
    constexpr u32 fractional_baud_register  = 0x28;
    constexpr u32 line_control_register     = 0x2c;
    constexpr u32 control_register          = 0x30;
    constexpr u32 interrupt_mask_register   = 0x38;
    constexpr u32 interrupt_status_register = 0x3c;
    constexpr u32 interrupt_clear_register  = 0x44;
    constexpr u32 transmit_full             = 1u << 5;
    constexpr u32 receive_fifo_empty        = 1u << 4;

    /// Register window backed by host memory, so the driver's volatile MMIO
    /// accesses land in an array the test can inspect.
    class register_window {
        public:
        [[nodiscard]] u64 base() const {
            return reinterpret_cast<u64>(registers_);
        }

        [[nodiscard]] u32 read(u32 offset) const {
            return registers_[offset / sizeof(u32)];
        }

        void write(u32 offset, u32 value) {
            registers_[offset / sizeof(u32)] = value;
        }

        private:
        alignas(4096) u32 registers_[0x1000 / sizeof(u32)]{};
    };

    ASTIA_TEST(initialize_programs_8n1_fifo_and_baud_divisors) {
        register_window             window;
        const hw::pl011::pl011_uart uart{window.base()};

        uart.initialize(48'000'000, 115200);

        // 48 MHz / (16 * 115200) = 26.041..., so IBRD=26 and FBRD=3.
        ASTIA_CHECK(window.read(control_register) == 0x301);
        ASTIA_CHECK(window.read(line_control_register) == 0x70);
        ASTIA_CHECK(window.read(integer_baud_register) == 26);
        ASTIA_CHECK(window.read(fractional_baud_register) == 3);
        ASTIA_CHECK(window.read(interrupt_mask_register) == 0);
        ASTIA_CHECK(window.read(interrupt_clear_register) == 0x7ff);
    }

    ASTIA_TEST(initialize_carries_a_rounded_fractional_divisor) {
        register_window             window;
        const hw::pl011::pl011_uart uart{window.base()};

        // 49,753,200 Hz at 115200 baud rounds FBRD to 64, which does not fit
        // in the six-bit register: the carry must land in IBRD.
        uart.initialize(49'753'200, 115200);

        ASTIA_CHECK(window.read(integer_baud_register) == 27);
        ASTIA_CHECK(window.read(fractional_baud_register) == 0);
    }

    ASTIA_TEST(initialize_without_a_clock_keeps_the_baud_divisors) {
        register_window             window;
        const hw::pl011::pl011_uart uart{window.base()};

        window.write(integer_baud_register, 0xaa);
        window.write(fractional_baud_register, 0xbb);

        uart.initialize(0);

        ASTIA_CHECK(window.read(integer_baud_register) == 0xaa);
        ASTIA_CHECK(window.read(fractional_baud_register) == 0xbb);
        ASTIA_CHECK(window.read(control_register) == 0x301);
    }

    ASTIA_TEST(write_byte_transmits_when_the_fifo_has_room) {
        register_window             window;
        const hw::pl011::pl011_uart uart{window.base()};

        ASTIA_CHECK(uart.write_byte('A'));
        ASTIA_CHECK(window.read(data_register) == 'A');
    }

    ASTIA_TEST(write_byte_reports_a_stuck_transmitter) {
        register_window             window;
        const hw::pl011::pl011_uart uart{window.base()};

        window.write(data_register, 0x55);
        window.write(flags_register, transmit_full);

        ASTIA_CHECK(!uart.write_byte('B'));
        ASTIA_CHECK(window.read(data_register) == 0x55);
    }

    ASTIA_TEST(write_helpers_emit_their_final_byte) {
        register_window             window;
        const hw::pl011::pl011_uart uart{window.base()};

        uart.write("abc");
        ASTIA_CHECK(window.read(data_register) == 'c');

        uart.write_line("x");
        ASTIA_CHECK(window.read(data_register) == '\n');

        uart.write_hex(0x1f, 4);
        ASTIA_CHECK(window.read(data_register) == 'f');

        uart.write_hex(0x1234, 32);
        ASTIA_CHECK(window.read(data_register) == '4');
    }

    ASTIA_TEST(receive_path_reads_the_fifo_and_flags) {
        register_window             window;
        const hw::pl011::pl011_uart uart{window.base()};

        window.write(flags_register, receive_fifo_empty);
        ASTIA_CHECK(uart.receive_empty());

        window.write(flags_register, 0);
        ASTIA_CHECK(!uart.receive_empty());

        window.write(data_register, 0x141);
        ASTIA_CHECK(uart.read_byte() == 'A');
        ASTIA_CHECK(uart.read_flags() == 0);
    }

    ASTIA_TEST(receive_interrupts_are_masked_and_cleared) {
        register_window             window;
        const hw::pl011::pl011_uart uart{window.base()};

        uart.enable_receive_interrupt();
        ASTIA_CHECK(window.read(interrupt_mask_register) ==
                    hw::pl011::pl011_uart::receive_interrupt_bits);

        uart.disable_receive_interrupt();
        ASTIA_CHECK(window.read(interrupt_mask_register) == 0);

        window.write(interrupt_status_register, 0x50);
        ASTIA_CHECK(uart.interrupt_status() == 0x50);

        uart.clear_interrupts(0x50);
        ASTIA_CHECK(window.read(interrupt_clear_register) == 0x50);
    }
} // namespace
