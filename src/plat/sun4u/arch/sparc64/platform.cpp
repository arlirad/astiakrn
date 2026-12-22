#include <astia/dev/uart_platform.hpp>

// The sun4u console is the firmware's NS16550 reached through the MMU-bypass
// ASI by arch/sparc64/serial.cpp.  The generic 16550 driver still references
// these platform hooks, so leave them inert (no byte PIO, no IRQ line).
namespace astia::dev {
    constinit pio_bus  uart16550_platform_pio{};
    constinit irq_line uart16550_platform_irq{};
} // namespace astia::dev
