#include <astia/arch/interrupts.hpp>
#include <astia/boot/framebuffer.hpp>
#include <astia/dev/uart_platform.hpp>
#include <astia/gfx/device.hpp>
#include <astia/plat/firmware.hpp>

#include "../../../../arch/riscv64/plic.hpp"
#include "board.hpp"

// QEMU virt exposes the console as an NS16550A MMIO block.  The generic 16550
// driver speaks COM1 port I/O, so the platform pio_bus forwards the legacy
// COM1 register window onto the MMIO block.  The UART interrupt line is the
// PLIC source enabled by plic::initialize() during early boot.
namespace astia::dev {
    namespace {
        using namespace astia::plat::riscv64_virt;

        constexpr u16 com1                = uart16550_base;
        constexpr u16 uart_register_count = 8;

        [[nodiscard]] bool in_uart(u16 port) {
            return port >= com1 && port < com1 + uart_register_count;
        }

        [[nodiscard]] volatile u8* uart_register(u16 port) {
            return reinterpret_cast<volatile u8*>(uart_base + (port - com1));
        }

        u8 read8(void*, u16 port) {
            if (!in_uart(port))
                return 0xff;

            return *uart_register(port);
        }

        u16 read16(void* context, u16 port) {
            return static_cast<u16>(read8(context, port)) |
                   static_cast<u16>(static_cast<u16>(read8(context, port + 1)) << 8);
        }

        u32 read32(void* context, u16 port) {
            u32 value = 0;

            for (u32 index = 0; index < 4; ++index) {
                value |= static_cast<u32>(read8(context, port + index)) << (index * 8);
            }

            return value;
        }

        void write8(void*, u16 port, u8 value) {
            if (!in_uart(port))
                return;

            *uart_register(port) = value;
        }

        void write16(void* context, u16 port, u16 value) {
            write8(context, port, static_cast<u8>(value));
            write8(context, port + 1, static_cast<u8>(value >> 8));
        }

        void write32(void* context, u16 port, u32 value) {
            for (u32 index = 0; index < 4; ++index) {
                write8(context, port + index, static_cast<u8>(value >> (index * 8)));
            }
        }
    } // namespace

    constinit pio_bus uart16550_platform_pio{nullptr, read8,   read16, read32,
                                             write8,  write16, write32};

    namespace {
        bool uart_irq_claim(void* context, astia::dev::irq_handler handler) {
            (void) context;

            return astia::arch::register_irq_handler(
                static_cast<u8>(astia::arch::riscv64::plic::uart_irq), handler);
        }

        bool uart_irq_unmask(void* context) {
            (void) context;

            // plic::initialize() already enabled the source for this hart.
            return true;
        }
    } // namespace

    constinit irq_line uart16550_platform_irq{nullptr, uart_irq_claim, uart_irq_unmask};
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
