#include <astia/dev/uart_platform.hpp>

namespace astia::dev {
    // The A10 UART0 is MMIO, not port I/O; the 16550 platform hooks stay
    // invalid and the sun4i console backend drives the UART instead.
    constinit pio_bus  uart16550_platform_pio{};
    constinit irq_line uart16550_platform_irq{};
} // namespace astia::dev
