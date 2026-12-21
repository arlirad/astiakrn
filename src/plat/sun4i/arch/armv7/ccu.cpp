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

    void enable_tcon0() {
        *register_at(ahb_gate1) |= ahb_gate1_lcd0;
        *register_at(lcd0_ch0_clock) = display_clock_enable;
    }

    void enable_pio() {
        *register_at(apb0_gate) |= apb0_pio;
    }

    void enable_usb_host() {
        *register_at(ahb_gate0) |= ahb_gate0_ehci0 | ahb_gate0_ehci1;

        volatile u32* const usb = register_at(usb_clock_reset);

        *usb |= usb_clock_phy;
        *usb &= ~(usb_reset_phy0 | usb_reset_phy1 | usb_reset_phy2);

        settle();
    }
} // namespace astia::plat::sun4i::ccu
