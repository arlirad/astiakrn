#include "board.hpp"
#include "sun4i_ccu.hpp"

namespace astia::plat::sun4i::ccu {
    namespace {
        volatile u32* register_at(u32 offset) {
            return reinterpret_cast<volatile u32*>(ccu_base + offset);
        }

        /// Short bus settle after a clock reconfiguration.
        void settle() {
            for (u32 spin = 0; spin < 1000; ++spin) {
                __asm__ volatile("" ::: "memory");
            }
        }
    } // namespace

    void enable_apb1(u32 bits) {
        *register_at(apb1_gate) |= bits;
    }

    void enable_uart0() {
        enable_apb1(apb1_uart0);
    }

    void set_video_pll() {
        volatile u32* const reg = register_at(pll3_video);

        // Disable first: the lock bit is sticky from the previous
        // configuration, so the poll below must not observe it before the
        // PLL has actually re-locked on the new N.
        *reg = pll3_integer_mode | pll3_n_270m;

        settle();

        *reg = pll3_enable | pll3_integer_mode | pll3_n_270m;

        settle();

        // The lock bit is advisory on this part (the mainline CCU driver does
        // not model it), so a bounded spin is enough: proceed after a short
        // wait even when it never asserts.
        for (u32 spin = 0; spin < 100000; ++spin) {
            if ((*reg & pll3_locked) != 0)
                break;
        }
    }

    void enable_display_engine() {
        *register_at(ahb_gate1) |= ahb_gate1_de_be0;
        *register_at(dram_gate) |= dram_gate_de_be0;
        *register_at(de_be0_clock) = display_clock_enable;
    }

    void enable_display_frontend() {
        *register_at(ahb_gate1) |= ahb_gate1_de_fe0;
        *register_at(dram_gate) |= dram_gate_de_fe0;
        *register_at(de_fe0_clock) = display_clock_enable;
    }

    void enable_tcon0() {
        *register_at(ahb_gate1) |= ahb_gate1_lcd0;
        *register_at(lcd0_ch0_clock) = display_clock_enable;
    }

    void enable_pio() {
        *register_at(apb0_gate) |= apb0_pio;
    }

    namespace {
        /// SDC0 clock register value for `hz` from the OSC24M source: the
        /// largest N with M = rate / 2^N <= 16.
        u32 mmc_clock_value(u32 hz) {
            if (hz == 0)
                hz = 400000;

            u32 divider  = (24000000u + hz - 1) / hz;
            u32 exponent = 0;

            while (divider > 16) {
                ++exponent;

                divider = (divider + 1) / 2;
            }

            return mmc_clock_enable | mmc_clock_osc24m | (exponent << 16) | (divider - 1);
        }
    } // namespace

    void set_mmc0_clock(u32 hz) {
        *register_at(sdc0_clock) = mmc_clock_value(hz);
    }

    void enable_mmc0(u32 hz) {
        *register_at(ahb_gate0) |= ahb_gate0_mmc0;

        *register_at(ahb_reset0) |= ahb_reset0_mmc0;
        *register_at(ahb_reset0) &= ~ahb_reset0_mmc0;

        set_mmc0_clock(hz);
    }

    void enable_usb_host() {
        *register_at(ahb_gate0) |= ahb_gate0_ehci0 | ahb_gate0_ehci1;

        volatile u32* const usb = register_at(usb_clock_reset);

        // The vendor driver opens both PHY interface clocks (bits 8 and 9).
        *usb |= usb_clock_phy | usb_clock_phy1;

        // Leave the PHY reset bits as the loader set them.  A/B on the
        // tablet: clearing them drops the WiFi module off the EHCI port
        // (PORTSC 0x1000), while the loader's value keeps it connected
        // (0x1003).  A cold bring-up that needs to pulse them can do so
        // explicitly once the reset polarity is verified.

        settle();
    }
} // namespace astia::plat::sun4i::ccu
