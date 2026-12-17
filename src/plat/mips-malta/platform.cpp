#include <astia/dev/uart_platform.hpp>

// The Malta FPGA UART is memory mapped (astia::hw::uart16550 through
// malta_console), so the shared 16550 driver's platform hooks stay inert:
// no byte PIO bus and no legacy IRQ line.
namespace astia::dev {
    constinit pio_bus  uart16550_platform_pio{};
    constinit irq_line uart16550_platform_irq{};
} // namespace astia::dev

// Malta has no firmware ACPI table container (no RSDP handoff, no fw_cfg).
namespace astia::plat {
    bool acpi_tables_size(u32&) {
        return false;
    }

    bool acpi_tables_read(u8*, u32) {
        return false;
    }
} // namespace astia::plat
