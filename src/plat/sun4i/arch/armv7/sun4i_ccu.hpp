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
    constexpr u32 ahb_gate1_de_fe0 = 1u << 14;

    /// DRAM gate: the display engine backend's DRAM port.
    constexpr u32 dram_gate        = 0x100;
    constexpr u32 dram_gate_de_be0 = 1u << 26;
    constexpr u32 dram_gate_de_fe0 = 1u << 25; // the A10 swaps FE0 and BE0 here

    /// AHB gate 0: the USB controllers (OTG and the two EHCI/OHCI pairs).
    constexpr u32 ahb_gate0       = 0x060;
    constexpr u32 ahb_gate0_otg   = 1u << 0;
    constexpr u32 ahb_gate0_ehci0 = 1u << 1;
    constexpr u32 ahb_gate0_ohci0 = 1u << 2;
    constexpr u32 ahb_gate0_ehci1 = 1u << 3;
    constexpr u32 ahb_gate0_ohci1 = 1u << 4;

    /// USB clock/reset register: PHY resets are bits 0:2 (1 = held in
    /// reset), the OHCI 48 MHz module clocks bits 6:7 and the shared PHY
    /// clock bit 8.
    constexpr u32 usb_clock_reset = 0x0cc;
    constexpr u32 usb_reset_phy0  = 1u << 0;
    constexpr u32 usb_reset_phy1  = 1u << 1;
    constexpr u32 usb_reset_phy2  = 1u << 2;
    constexpr u32 usb_clock_ohci0 = 1u << 6;
    constexpr u32 usb_clock_ohci1 = 1u << 7;
    constexpr u32 usb_clock_phy   = 1u << 8;
    constexpr u32 usb_clock_phy1  = 1u << 9;

    /// DE-BE0 module clock: gate, reset deassert, PLL3 parent, divide by 1.
    constexpr u32 de_be0_clock = 0x104;
    constexpr u32 de_fe0_clock = 0x10c;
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
    void enable_display_frontend();

    /// Gate TCON0's clocks (bus and module).
    void enable_tcon0();

    /// Gate the PIO block so the LCD pin mux can be programmed.
    void enable_pio();

    /// Open the host-side USB clocks: the EHCI AHB gates, the shared PHY
    /// clock and the three PHY resets.  The OHCI 48 MHz module clocks stay
    /// closed until an OHCI driver exists.
    void enable_usb_host();

    /// AHB gate 0: the four SD/MMC controllers; MMC0 is the tablet's slot.
    constexpr u32 ahb_gate0_mmc0 = 1u << 8;

    /// AHB reset register 0 (a set bit holds the module in reset).
    constexpr u32 ahb_reset0      = 0x02c;
    constexpr u32 ahb_reset0_mmc0 = 1u << 8;

    /// SDC0 module clock: gate bit31, source bit24 (0 = OSC24M, 1 = PLL6),
    /// N exponent bits 18:16 and M divider bits 3:0 (minus one), so the rate
    /// is source / 2^N / M.
    constexpr u32 sdc0_clock       = 0x088;
    constexpr u32 mmc_clock_enable = 1u << 31;
    constexpr u32 mmc_clock_osc24m = 0u << 24;

    /// Open MMC0's bus gate, release its reset and set its module clock at
    /// `hz` (clamped to a sane default when zero).
    void enable_mmc0(u32 hz);

    /// Set the SDC0 module clock without touching the bus gate or the module
    /// reset, so a running controller keeps its register state.
    void set_mmc0_clock(u32 hz);
} // namespace astia::plat::sun4i::ccu
