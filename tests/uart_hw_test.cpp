// The hw::uart16550 console driver against a fake MMIO window: divisor
// rounding/clamping and the THRE byte-drop limit.

#include <astia/hw/uart16550.hpp>

#include "test.hpp"

namespace {
    using astia::hw::uart16550;

    // Register indices (16550 with DLAB off; 0/1 are the divisor latch).
    constexpr astia::u32 data_register  = 0;
    constexpr astia::u32 divisor_low    = 0;
    constexpr astia::u32 divisor_high   = 1;
    constexpr astia::u32 line_status    = 5;
    constexpr astia::u32 transmit_empty = 1u << 5;

    struct fake_uart {
        astia::u8 registers[8]{};

        uart16550 driver() {
            return uart16550(reinterpret_cast<astia::u64>(registers), 0,
                             astia::hw::uart_access::mmio_byte);
        }

        astia::u32 divisor() const {
            return static_cast<astia::u32>(registers[divisor_low]) |
                   (static_cast<astia::u32>(registers[divisor_high]) << 8);
        }
    };
} // namespace

ASTIA_TEST(uart16550_rounds_the_divisor_to_the_nearest_latch) {
    fake_uart uart;
    auto      driver = uart.driver();

    // 1_800_000 / (16 * 115200) truncates to 0; the nearest divisor is 1.
    driver.initialize(1'800'000, 115'200);

    ASTIA_CHECK(uart.divisor() == 1);

    // Exact division stays exact.
    driver.initialize(1'843'200, 115'200);

    ASTIA_CHECK(uart.divisor() == 1);

    // 3_686'400 / (16 * 115200) = 2 exactly.
    driver.initialize(3'686'400, 115'200);

    ASTIA_CHECK(uart.divisor() == 2);

    // A clock too slow for the baud rate rounds to 0: the transmitter
    // needs the shortest divisor instead.
    driver.initialize(1'600, 115'200);

    ASTIA_CHECK(uart.divisor() == 1);
}

ASTIA_TEST(uart16550_clamps_the_divisor_to_16_bits) {
    fake_uart uart;
    auto      driver = uart.driver();

    // 4 GHz / (16 * 300) is far past the 16-bit latch.
    driver.initialize(4'000'000'000u, 300);

    ASTIA_CHECK(uart.divisor() == 0xFFFF);
}

ASTIA_TEST(uart16550_writes_a_byte_when_the_transmitter_is_ready) {
    fake_uart uart;
    auto      driver = uart.driver();

    uart.registers[line_status] = transmit_empty;

    driver.write("A");

    ASTIA_CHECK(uart.registers[data_register] == 'A');
}

ASTIA_TEST(uart16550_drops_a_byte_when_the_transmitter_never_drains) {
    fake_uart uart;
    auto      driver = uart.driver();

    uart.registers[line_status] = 0;

    driver.write("B");

    ASTIA_CHECK(uart.registers[data_register] == 0);
}
