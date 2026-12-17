#pragma once

#include <astia/common.hpp>

// Allwinner A10 clock control unit.  Only the module gates the A10 port
// needs so far: peripherals stay deaf until their bus gate is opened.
// Sources: A10 User Manual "CCU" and the sun4i-a10 CCU clock bindings.
namespace astia::plat::sun4i::ccu {
    /// APB1 module gate register (UARTs live on APB1).
    constexpr u32 apb1_gate  = 0x06c;
    constexpr u32 apb1_uart0 = 1u << 16;

    /// Open the given APB1 module gates.
    void enable_apb1(u32 bits);

    /// UART0's APB1 gate.  The A10 timer needs no gate: Timer0 runs from
    /// OSC24M directly.
    void enable_uart0();
} // namespace astia::plat::sun4i::ccu
