#pragma once

#include <astia/common.hpp>

// Fixed addresses of the QEMU `malta` machine used before any firmware or
// device tree data is parsed.  The FPGA 16550 sits at physical 0x1f000900 with
// regshift=3: each register occupies an 8-byte stride.  Earlier assumptions of
// 0xbfd003f8/0x1fd003f8 do not resolve to the console on QEMU 11; the UART
// windows are probed with the scratch register before the first write.
namespace astia::plat::mips_malta {
    constexpr u64 uart_kseg1_base = 0xbf000900;
    constexpr u64 uart_kseg0_base = 0x9f000900;
    constexpr u64 uart_size       = 0x40;
    constexpr u64 ram_base        = 0x80000000;
} // namespace astia::plat::mips_malta
