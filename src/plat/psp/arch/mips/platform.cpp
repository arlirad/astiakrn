#include <astia/dev/uart_platform.hpp>

// Uart4 is driven directly (psp_uart.cpp), so the shared 16550 driver's
// platform hooks stay inert.
namespace astia::dev {
    constinit pio_bus  uart16550_platform_pio{};
    constinit irq_line uart16550_platform_irq{};
} // namespace astia::dev

// No ACPI on the PSP.
namespace astia::plat {
    bool acpi_tables_size(u32&) {
        return false;
    }

    bool acpi_tables_read(u8*, u32) {
        return false;
    }
} // namespace astia::plat
