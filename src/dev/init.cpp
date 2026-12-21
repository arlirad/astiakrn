#include <astia/dev/uart_platform.hpp>
#include <astia/init.hpp>
#include <astia/log.hpp>

using logs = astia::log::context<"dev">::child<"framebuffer">;

#include "chr/pseudo.hpp"
#include "chr/tty/framebuffer_console.hpp"
#include "chr/tty/uart16550_tty.hpp"
#include "chr/tty/virtual_tty.hpp"

namespace astia::dev {
    // UART bring-up first: the console must be solid before paging,
    // heap or interrupts exist.  The ring/IRQ half is a separate step
    // because it needs the PIC remap and IDT that `interrupts` arms.
    static core::task<void> step_uart16550(init::context&) {
        // Platforms without the legacy 16550 (AArch64 uses the PL011 for the
        // diagnostic console) leave the byte-PIO bus invalid.
        if (!uart16550_platform_pio.valid())
            co_return astia::error_t::enone;

        co_return (uart16550_init()) ? astia::error_t::enone : astia::error_t::eio;
    }

    static core::task<void> step_uart16550_irq(init::context&) {
        // The console itself only needs the byte-PIO bus: register it even
        // when the platform has no UART interrupt line, so early diagnostics
        // reach the serial port on polled-only ports (RISC-V virt).
        if (!uart16550_platform_pio.valid())
            co_return astia::error_t::enone;

        co_return (uart16550_init_irq()) ? astia::error_t::enone : astia::error_t::eio;
    }

    static core::task<void> step_virtual_tty(init::context&) {
        co_return (virtual_tty_init()) ? astia::error_t::enone : astia::error_t::eio;
    }

    static core::task<void> step_framebuffer(init::context& ctx) {
        if (ctx.info == nullptr || !ctx.info->framebuffer.valid()) {
            logs::info("framebuffer: unavailable");

            co_return astia::error_t::enone;
        }

        const bool ready = framebuffer_console_init(ctx.info);

        logs::info("framebuffer: %s", ready ? "ready" : "failed");

        if (!ready)
            co_return astia::error_t::eio;

        // The virtual-terminal step selects the graphical backend once the
        // ttys exist; until then diagnostics keep going to the UART.
        co_return astia::error_t::enone;
    }

    static core::task<void> step_pseudo(init::context&) {
        co_return (pseudo_devices_init()) ? astia::error_t::enone : astia::error_t::eio;
    }
} // namespace astia::dev

ASTIA_INIT_STEP(early, uart16550, astia::dev::step_uart16550)
ASTIA_INIT_STEP(devices, uart16550_irq, astia::dev::step_uart16550_irq, "uart16550",
                "interrupts", "fs")
ASTIA_INIT_STEP(devices, virtual_tty, astia::dev::step_virtual_tty, "uart16550_irq", "fs",
                "framebuffer")
ASTIA_INIT_STEP(devices, framebuffer, astia::dev::step_framebuffer, "boot_info", "paging")
ASTIA_INIT_STEP(devices, pseudo, astia::dev::step_pseudo, "fs")
