#include <astia/arch/interrupts.hpp>
#include <astia/arch/mips/cp0.hpp>
#include <astia/dev/uart_platform.hpp>

#include "board.hpp"

// The generic 16550 device driver reaches the Malta FPGA console through the
// pio_bus capability.  The FPGA UART is MMIO with an 8-byte register stride,
// so the "port" offset (uart16550_base + register index) is translated to the
// corresponding 32-bit register.  There is no interrupt line wired yet.

namespace {
    using namespace astia;

    volatile u32* register_of(u16 port) {
        const u32 index = static_cast<u32>(port - dev::uart16550_base);

        return reinterpret_cast<volatile u32*>(
            plat::malta::uart_base +
            (static_cast<u64>(index) << plat::malta::uart_register_shift));
    }

    u8 read8(void*, u16 port) {
        return static_cast<u8>(*register_of(port));
    }

    u16 read16(void*, u16 port) {
        return static_cast<u16>(*register_of(port));
    }

    u32 read32(void*, u16 port) {
        return *register_of(port);
    }

    void write8(void*, u16 port, u8 value) {
        *register_of(port) = value;
    }

    void write16(void*, u16 port, u16 value) {
        *register_of(port) = value;
    }

    void write32(void*, u16 port, u32 value) {
        *register_of(port) = value;
    }

    // QEMU wires the Malta FPGA UART to CPU interrupt pin IP4.
    constexpr u8 console_irq = 4;

    bool claim_console_irq(void*, astia::arch::irq_handler handler) {
        return astia::arch::register_irq_handler(console_irq, handler);
    }

    bool unmask_console_irq(void*) {
        if (!astia::arch::unmask_irq_handler(console_irq))
            return false;

        astia::arch::mips::cp0::write_status(
            astia::arch::mips::cp0::read_status() |
            astia::arch::mips::cp0::status_im(console_irq));

        return true;
    }
} // namespace

namespace astia::dev {
    pio_bus uart16550_platform_pio{nullptr, read8,   read16, read32,
                                   write8,  write16, write32};

    irq_line uart16550_platform_irq{nullptr, claim_console_irq, unmask_console_irq};
} // namespace astia::dev
