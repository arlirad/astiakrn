#pragma once

#include <astia/common.hpp>

// PSP-1000 (01g) addresses, all through KSEG1 (uncached). Register layouts
// follow what jpcsp models (jpcsp/memory/mmio/MMIO.java and the handlers it
// registers); none of them have been checked on hardware yet.
namespace astia::plat::psp {
    // Physical RAM: 32 MiB at 0x08000000, KSEG0 view at 0x88000000.
    inline constexpr u32 ram_physical = 0x08000000u;
    inline constexpr u32 ram_size     = 0x02000000u;

    // Interrupt controller. Three banks of (pending, raw, enable) words at
    // +0x00/+0x04/+0x08, +0x10/+0x14/+0x18, +0x20/+0x24/+0x28. Any pending
    // and enabled line raises CPU interrupt IP2.
    inline constexpr u32 intc_base      = 0xBC300000u;
    inline constexpr u32 intc_pending0  = 0x00;
    inline constexpr u32 intc_enable0   = 0x08;
    inline constexpr u32 irq_systimer0  = 15;
    inline constexpr u32 cause_ip2_bit  = 10;
    inline constexpr u32 status_im2_bit = 10;

    // System timer 0 (IRQ 15). Status: bits 0-21 period, bit 22 interrupt
    // enable, bit 23 running. The period is in 1/48 MHz units scaled by the
    // prescaler (+0x08 numerator, +0x0C denominator); reading the status
    // word acknowledges the interrupt and re-arms it.
    inline constexpr u32 systimer0_base        = 0xBC500000u;
    inline constexpr u32 systimer_status       = 0x00;
    inline constexpr u32 systimer_prescale_num = 0x08;
    inline constexpr u32 systimer_prescale_den = 0x0C;
    inline constexpr u32 systimer_irq_enable   = 1u << 22;
    inline constexpr u32 systimer_running      = 1u << 23;
    inline constexpr u32 systimer_period_mask  = 0x003FFFFFu;

    // Free-running microsecond counter.
    inline constexpr u32 systime_base = 0xBC600000u;

    // Uart4, the debug/hpremote UART. jpcsp's astia patch prints bytes
    // written to the data register and treats +0x40 as an exit request.
    inline constexpr u32 uart4_base         = 0xBE4C0000u;
    inline constexpr u32 uart_data          = 0x00;
    inline constexpr u32 uart_status        = 0x18;
    inline constexpr u32 uart_status_txfull = 0x20;
    inline constexpr u32 uart_jpcsp_exit    = 0x40;

    // Display: DMAC+ LCD registers and VRAM (uncached view of 0x04000000).
    inline constexpr u32 dmacplus_base       = 0xBC800000u;
    inline constexpr u32 lcd_framebuffer     = 0x100;
    inline constexpr u32 lcd_pixel_format    = 0x104;
    inline constexpr u32 lcd_width           = 0x108;
    inline constexpr u32 lcd_stride          = 0x10C;
    inline constexpr u32 lcd_flags           = 0x110;
    inline constexpr u32 lcd_format_abgr8888 = 0;
    inline constexpr u32 lcd_flag_enabled    = 1;
    inline constexpr u32 vram_base           = 0x44000000u;
    inline constexpr u32 screen_width        = 480;
    inline constexpr u32 screen_height       = 272;
    inline constexpr u32 screen_stride       = 512;

    // Value-returning accessors on purpose: `(void) ref_to_volatile()` is a
    // discarded function call, which C++ does not turn into a load, and some
    // registers here (system timer status) only take effect when read.
    inline u32 read32(u32 address) {
        return *reinterpret_cast<volatile u32*>(static_cast<usz>(address));
    }

    inline void write32(u32 address, u32 value) {
        *reinterpret_cast<volatile u32*>(static_cast<usz>(address)) = value;
    }
} // namespace astia::plat::psp
