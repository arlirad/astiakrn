#pragma once

#include <astia/common.hpp>

// Fixed addresses of the QEMU Malta machine used by the bring-up stage.
// Addresses are the sign-extended 64-bit KSEG forms: MIPS64 requires bits
// 63:32 to match bit 31 for KSEG0/KSEG1.
namespace astia::plat::malta {
    /// Malta FPGA 16550 UART, uncached KSEG1.  QEMU wires it to serial_hd(2)
    /// (the third -serial), not to the first two ISA serial ports.
    inline constexpr u64 uart_base = 0xffffffffbf000900;

    /// QEMU models the UART register file with regshift 3: one 32-bit word
    /// every 8 bytes.
    inline constexpr u32 uart_register_stride = 8;

    /// RAM window as seen through KSEG0 (256 MiB by default).
    inline constexpr u64 ram_base   = 0xffffffff80000000;
    inline constexpr u64 ram_window = 0x10000000;
} // namespace astia::plat::malta
