#pragma once

#include <astia/common.hpp>
#include <astia/hw/uart16550.hpp>

// Fixed addresses of the QEMU Malta machine used by the bring-up stage.
// Addresses are the sign-extended 64-bit KSEG forms: MIPS64 requires bits
// 63:32 to match bit 31 for KSEG0/KSEG1.
namespace astia::plat::malta {
    /// Malta FPGA 16550 UART, uncached KSEG1.  QEMU wires it to serial_hd(2)
    /// (the third -serial), not to the first two ISA serial ports.
    inline constexpr u64 uart_base = 0xffffffffbf000900;

    /// QEMU models the UART register file with regshift 3 (one register every
    /// 8 bytes), accessed as 32-bit native-endian words.  Only the low byte
    /// lane of a 32-bit store reaches the device on this big-endian bus.
    inline constexpr u32             uart_register_shift = 3;
    inline constexpr hw::uart_access uart_access         = hw::uart_access::mmio_word32;

    /// QEMU's 16550 model ignores the baud rate, so no divisor is programmed.
    inline constexpr u32 uart_clock = 0;

    /// RAM window as seen through KSEG0 (256 MiB by default).
    inline constexpr u64 ram_base   = 0xffffffff80000000;
    inline constexpr u64 ram_window = 0x10000000;
} // namespace astia::plat::malta
