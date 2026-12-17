#include <astia/dev/uart_platform.hpp>

namespace astia::dev {
    // The ARMv7 virt machine has no 16550 UART; the 8250-compatible platform
    // hooks stay invalid so the generic driver never claims a device.
    constinit pio_bus  uart16550_platform_pio{};
    constinit irq_line uart16550_platform_irq{};
} // namespace astia::dev
