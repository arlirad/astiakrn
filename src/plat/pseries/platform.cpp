#include <astia/dev/uart_platform.hpp>

// pseries has no 16550 by default (hvterm is the console).  The generic dev
// init checks these capabilities and skips the UART tty when they are not
// valid; the NS16550 fallback path fills them when a DTB node is present.
namespace astia::dev {
    constinit pio_bus  uart16550_platform_pio{};
    constinit irq_line uart16550_platform_irq{};
} // namespace astia::dev
