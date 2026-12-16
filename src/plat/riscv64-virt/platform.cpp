#include <astia/boot/framebuffer.hpp>
#include <astia/dev/uart_platform.hpp>
#include <astia/gfx/device.hpp>
#include <astia/plat/firmware.hpp>

// QEMU virt has no legacy 16550 device model on the PCI/ISA side and no ACPI:
// the generic drivers still reference these hooks, so they stay inert.
namespace astia::dev {
    constinit pio_bus  uart16550_platform_pio{};
    constinit irq_line uart16550_platform_irq{};
} // namespace astia::dev

namespace astia::gfx::detail {
    device* probe_boot(const boot::framebuffer_info&) {
        return nullptr;
    }

    device* probe_i915(const boot::framebuffer_info&) {
        return nullptr;
    }

    device* probe_amdgpu(const boot::framebuffer_info&) {
        return nullptr;
    }
} // namespace astia::gfx::detail

namespace astia::plat {
    bool acpi_tables_size(u32& size) {
        (void) size;

        return false;
    }

    bool acpi_tables_read(u8* destination, u32 capacity) {
        (void) destination;
        (void) capacity;

        return false;
    }
} // namespace astia::plat
