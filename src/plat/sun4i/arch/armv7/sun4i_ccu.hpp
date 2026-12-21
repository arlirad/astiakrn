#pragma once

#include <astia/common.hpp>

// Allwinner A10 clock control unit.  Only the module gates the A10 port
// needs so far: peripherals stay deaf until their bus gate is opened.
// Sources: A10 User Manual "CCU" and the sun4i-a10 CCU clock bindings.
namespace astia::plat::sun4i::ccu {
    /// APB1 module gate register (UARTs live on APB1).
    constexpr u32 apb1_gate  = 0x06c;
    constexpr u32 apb1_uart0 = 1u << 16;

    /// Video PLL (PLL3): bit31 enable, bit15 integer mode (3 MHz * N), bits6:0
    /// N factor.  Integer mode with N = 90 is the 270 MHz the display divides
    /// down to the panel's 45 MHz pixel clock; with bit15 clear the fractional
    /// engine drives the rate instead and N is only one of its inputs.
    constexpr u32 pll3_video        = 0x010;
    constexpr u32 pll3_enable       = 1u << 31;
    constexpr u32 pll3_locked       = 1u << 28;
    constexpr u32 pll3_integer_mode = 1u << 15;
    constexpr u32 pll3_n_270m       = 90;

    /// APB0 gate: the PIO block must be clocked before its pin mux registers
    /// respond on a cold boot.
    constexpr u32 apb0_gate = 0x068;
    constexpr u32 apb0_pio  = 1u << 5;

    /// AHB gate 1: LCD0 (TCON0) and the display engine backend.
    constexpr u32 ahb_gate1        = 0x064;
    constexpr u32 ahb_gate1_lcd0   = 1u << 4;
    constexpr u32 ahb_gate1_de_be0 = 1u << 12;

    /// DRAM gate: the display engine backend's DRAM port.
    constexpr u32 dram_gate        = 0x100;
    constexpr u32 dram_gate_de_be0 = 1u << 26;

    /// DE-BE0 module clock: gate, reset deassert, PLL3 parent, divide by 1.
    constexpr u32 de_be0_clock = 0x104;
    /// TCON0 channel 0 clock: gate, reset deassert, PLL3 parent.
    constexpr u32 lcd0_ch0_clock = 0x118;

    constexpr u32 display_clock_enable = 0xc0000000u;

    /// Open the given APB1 module gates.
    void enable_apb1(u32 bits);

    /// UART0's APB1 gate.  The A10 timer needs no gate: Timer0 runs from
    /// OSC24M directly.
    void enable_uart0();

    /// Program the video PLL to 270 MHz (the display divides it down to the
    /// panel's 45 MHz pixel clock).
    void set_video_pll();

    /// Gate the display engine backend's clocks (bus, DRAM port, module).
    void enable_display_engine();

    /// Gate TCON0's clocks (bus and module).
    void enable_tcon0();

    /// Gate the PIO block so the LCD pin mux can be programmed.
    void enable_pio();
} // namespace astia::plat::sun4i::ccu
