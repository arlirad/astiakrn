#pragma once

#include <astia/common.hpp>

// Fixed addresses of the QEMU `pc` machine (i440FX + PIIX) the early stage
// relies on before any firmware table is parsed.  The stage is deliberately
// minimal: one serial port, the legacy PIC/PIT pair, and low RAM.

namespace astia::plat::i686_pc {
    /// COM1: the 16550 UART pair the stage prints through.
    constexpr u16 com1_base = 0x3F8;
    constexpr u8  com1_irq  = 4;

    /// The UART's crystal-derived clock; divisor = clock / (16 * baud).
    constexpr u32 com1_clock = 1843200;

    /// Where the Multiboot loader leaves the info structure when it has no
    /// better place; the entry passes the real pointer, this is only the
    /// documented fallback.
    constexpr u32 multiboot_info_default = 0x9000;

    /// Legacy text-mode framebuffer; the stage keeps the serial console as
    /// the only output but leaves the window mapped by PSE pages.
    constexpr u32 vga_text_base = 0xB8000;

    /// Conventional load address of a Multiboot kernel image.
    constexpr u32 kernel_load_base = 0x100000;
} // namespace astia::plat::i686_pc
