#pragma once

#include <astia/common.hpp>

// Fixed MMIO windows and interrupt lines of the Allwinner A10 (sun4i).
// Sources: Allwinner A10 User Manual, QEMU hw/arm/allwinner-a10.c,
// hw/timer/allwinner-a10-pit.c and hw/intc/allwinner-a10-pic.c.
namespace astia::plat::sun4i {
    // SDRAM starts at 0x40000000; u-boot loads the kernel at
    // ram_base + 0x8000 (see cmake/linker/sun4i-armv7.ld).  The A10 addresses
    // up to 1 GiB of DRAM, the bound used to validate boot handoff pointers.
    constexpr u64 ram_base   = 0x40000000;
    constexpr u64 ram_window = 0x40000000;

    // UART0 is 16550-compatible with one 32-bit register per 4-byte stride.
    constexpr u64 uart0_base    = 0x01c28000;
    constexpr u64 uart0_size    = 0x400;
    constexpr u32 uart0_irq     = 1;
    constexpr u32 uart_clock_hz = 24000000; // OSC24M

    // Timer block (PIT): Timer0/Timer1 plus the watchdog.
    constexpr u64 timer_base     = 0x01c20c00;
    constexpr u64 timer_size     = 0x100;
    constexpr u32 timer0_irq     = 22;
    constexpr u32 timer1_irq     = 23;
    constexpr u32 timer_clock_hz = 24000000; // OSC24M

    // PWM block: one 24 MHz clock, two channels, 16-bit period/duty.
    constexpr u64 pwm_base = 0x01c20e00;
    constexpr u64 pwm_size = 0x0c;

    // Real-time clock in the PRCM block: YMD/HMS registers, not a
    // seconds counter (the RTC driver converts them).
    constexpr u64 rtc_base = 0x01c20d00;
    constexpr u64 rtc_size = 0x400;

    // Interrupt controller (INTC): three 32-bit banks cover the A10 lines.
    constexpr u64 intc_base = 0x01c20400;
    constexpr u64 intc_size = 0x400;

    // First A10 peripheral block; everything from here up to RAM is mapped
    // as device memory by the early MMU setup.
    constexpr u64 device_window_base = 0x01c00000;

    // QEMU's cubieboard machine offers no device tree to a bare-metal ELF
    // handoff, so the port assumes this much DRAM there.  Hardware sizes come
    // from ATAGS/FDT.
    constexpr u64 qemu_default_ram = 0x20000000; // 512 MiB

    // Clock control unit: gates the UART/timer module clocks on hardware.
    constexpr u64 ccu_base = 0x01c20000;
    constexpr u64 ccu_size = 0x400;

    // LCD timing controller 0, the display engine's frontend 0 and backend 0,
    // and the pin controller.  All sit in the A10 peripheral window mapped as
    // device memory by the early MMU.
    constexpr u64 tcon0_base  = 0x01c0c000;
    constexpr u64 de_fe0_base = 0x01e00000;
    constexpr u64 de_be0_base = 0x01e60000;
    constexpr u64 pio_base    = 0x01c20800;

    // USB: one OTG/MUSB controller plus two EHCI/OHCI host pairs, all fed by
    // one shared PHY block.  The tablet's USB WiFi module is on the second
    // host pair (FEX [usb_wifi_para] usb_wifi_usbc_num = 2).
    constexpr u64 usb_otg_base  = 0x01c13000;
    constexpr u64 usb_phy_base  = 0x01c13400; // shared PHY control
    constexpr u64 usb_pmu1_base = 0x01c14800; // HCI PHY1 pass-through
    constexpr u64 usb_pmu2_base = 0x01c1c800; // HCI PHY2 pass-through
    constexpr u64 ehci0_base    = 0x01c14000;
    constexpr u64 ohci0_base    = 0x01c14400;
    constexpr u64 ehci1_base    = 0x01c1c000;
    constexpr u64 ohci1_base    = 0x01c1c400;
    constexpr u32 usb_otg_irq   = 38;
    constexpr u32 ehci0_irq     = 39;
    constexpr u32 ehci1_irq     = 40;
    constexpr u32 ohci0_irq     = 64;
    constexpr u32 ohci1_irq     = 65;

    // SD/MMC: SDC0 is the tablet's SD slot (FEX [mmc0_para]); the card detect
    // switch is PH1.
    constexpr u64 mmc0_base = 0x01c0f000;
    constexpr u32 mmc0_irq  = 32;
} // namespace astia::plat::sun4i
