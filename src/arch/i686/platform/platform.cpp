#include <astia/arch/entropy.hpp>
#include <astia/arch/platform.hpp>
#include <astia/dev/uart_platform.hpp>

#include "io.hpp"
#include "pic.hpp"

// Platform facts for the i686 PC port: machine identity, the single boot
// CPU of M1, the debug-exit device, the UART's port/IRQ plumbing and the
// optional entropy hooks.  Mirrors the x86_64 platform layer with 32-bit
// register widths.

namespace {
    using namespace astia;
    using namespace astia::arch::i686;

    u8 pio_read8(void*, u16 port) {
        return inb(port);
    }

    u16 pio_read16(void*, u16 port) {
        return inw(port);
    }

    u32 pio_read32(void*, u16 port) {
        return inl(port);
    }

    void pio_write8(void*, u16 port, u8 value) {
        outb(port, value);
    }

    void pio_write16(void*, u16 port, u16 value) {
        outw(port, value);
    }

    void pio_write32(void*, u16 port, u32 value) {
        outl(port, value);
    }

    constexpr u8 com1_irq = 4; // legacy COM1 line on the master PIC

    bool uart_irq_claim(void*, astia::dev::irq_handler handler) {
        return astia::arch::register_irq_handler(com1_irq, handler);
    }

    bool uart_irq_unmask(void*) {
        astia::arch::i686::pic::unmask(com1_irq);

        return true;
    }
} // namespace

namespace astia::dev {
    constinit pio_bus uart16550_platform_pio{
        nullptr, pio_read8, pio_read16, pio_read32,
        pio_write8, pio_write16, pio_write32};

    constinit irq_line uart16550_platform_irq{nullptr, uart_irq_claim,
                                              uart_irq_unmask};
} // namespace astia::dev

namespace astia::arch {
    const char* machine_name() {
        return "pc-i686";
    }

    bool init_scheduler() {
        return true;
    }

    namespace platform {
        u32 online_cpu_count() {
            return 1;
        }

        void debug_exit(u32 status) {
            // QEMU isa-debug-exit sits at this I/O port by default.  Writing
            // it is a no-op when the device is not attached.
            constexpr u16 port = 0x501;

            for (u32 attempt = 0; attempt < 8; ++attempt) {
                i686::outb(port, static_cast<u8>(status));
            }
        }
    } // namespace platform

    u32 hardware_random(u64* words, u32 capacity) {
        // No architectural RNG on i686; QEMU's qemu32 CPU has none either.
        (void) words;
        (void) capacity;

        return 0;
    }

    u64 cycle_counter() {
        u32 low  = 0;
        u32 high = 0;

        asm volatile("rdtsc" : "=a"(low), "=d"(high));

        return (static_cast<u64>(high) << 32) | low;
    }

    bool wall_clock(u64& stamp) {
        (void) stamp;

        return false;
    }

    bool set_wall_clock(u64 stamp) {
        (void) stamp;

        return false;
    }
} // namespace astia::arch
