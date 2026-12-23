#include <astia/arch/cpu.hpp>
#include <astia/arch/timer.hpp>
#include <astia/log.hpp>

#include "board.hpp"
#include "sun4i_ccu.hpp"
#include "sun4i_panel.hpp"

namespace astia::plat::sun4i::panel {
    namespace {
        // PIO banks are 0x24 bytes apart: config 0x00, data 0x10, pull 0x1c.
        constexpr u32 pio_bank_stride = 0x24;
        constexpr u32 pio_data        = 0x10;
        constexpr u32 pio_cfg_base    = 0x00;
        constexpr u32 pio_bank_b      = 1;
        constexpr u32 pio_bank_h      = 7;

        constexpr u32 pin_cfg_mask = 0xfu;

        // Panel control lines from the recovered FEX.
        constexpr u32 backlight_pin = 7; // PH7
        constexpr u32 power_pin     = 8; // PH8
        constexpr u32 pwm_pin       = 2; // PB2, mux 2

        constexpr u32 pwm_ctrl = 0x00;
        constexpr u32 pwm_ch0  = 0x04;

        constexpr u32 pwm_en              = 1u << 4;
        constexpr u32 pwm_polarity        = 1u << 5; // 1 = inverted output
        constexpr u32 pwm_clk_gate        = 1u << 6;
        constexpr u32 pwm_prescaler_shift = 0;

        // 24 MHz / 120 (prescaler 0) / 17 = 11.76 kHz, close to the FEX's
        // 12 kHz and the coarsest but simplest backlight setting.
        constexpr u32 pwm_period = 17;

        /// Panel sequencing needs real milliseconds between rails, signals
        /// and the backlight; the arch timer is already running this early.
        void delay_ms(u32 milliseconds) {
            // Some boot flows reach the panel before the arch timer step; with
            // no tick source there is nothing to wait on.
            if (astia::arch::timer_hz() == 0)
                return;

            const u64 wait  = static_cast<u64>(milliseconds) * 1000000u;
            const u64 start = astia::arch::timer_ns();

            // If the source stops advancing the loop would never end, so bound
            // it: a dead timer costs one bounded spin, a live one is
            // unaffected.
            constexpr u32 max_spins = 200000000;

            for (u32 spins = 0; astia::arch::timer_ns() - start < wait; ++spins) {
                if (spins >= max_spins) {
                    static bool warned = false;
                    if (!warned) {
                        warned = true;

                        astia::log::context<"sun4i">::child<"panel">::warning(
                            "delay_ms capped: timer source stopped advancing");
                    }

                    break;
                }

                astia::arch::cpu::relax();
            }
        }

        // Panel datasheets want the rails settled before any signal, the
        // raster stable before the backlight, and the light off before either
        // is removed.
        constexpr u32 power_settle_ms     = 20;
        constexpr u32 raster_settle_ms    = 20;
        constexpr u32 backlight_settle_ms = 10;
        constexpr u32 raster_to_power_ms  = 20; // t4: raster stopped -> VDD off
        constexpr u32 power_off_settle_ms = 20;

        volatile u32* reg(u64 base, u32 offset) {
            return reinterpret_cast<volatile u32*>(base + offset);
        }

        volatile u32* pio(u32 bank, u32 offset) {
            return reg(pio_base, bank * pio_bank_stride + offset);
        }

        void set_mux(u32 bank, u32 pin, u32 function) {
            const u32 shift = (pin & 7u) * 4u;
            const u32 index = pin / 8u;

            volatile u32* cfg = pio(bank, pio_cfg_base + index * 4u);

            u32 value = *cfg;

            value &= ~(pin_cfg_mask << shift);
            value |= (function & pin_cfg_mask) << shift;
            *cfg = value;
        }

        void set_output(u32 bank, u32 pin) {
            set_mux(bank, pin, 1); // output
        }

        void set_data(u32 bank, u32 pin, bool high) {
            volatile u32* data = pio(bank, pio_data);

            u32 value = *data;

            if (high)
                value |= 1u << pin;
            else
                value &= ~(1u << pin);

            *data = value;
        }

        void pwm_write(u32 offset, u32 value) {
            *reg(pwm_base, offset) = value;
        }

        u32 pwm_read(u32 offset) {
            return *reg(pwm_base, offset);
        }

        void pwm_set_duty(u32 duty) {
            if (duty > pwm_period)
                duty = pwm_period;

            pwm_write(pwm_ch0, ((pwm_period - 1) << 16) | duty);
        }

        void pwm_enable(bool enabled) {
            u32 ctrl = pwm_read(pwm_ctrl);

            ctrl |= pwm_clk_gate;
            ctrl &= ~pwm_polarity; // active-high duty: the loader leaves it so
            ctrl &= ~(0xfu << pwm_prescaler_shift); // prescaler 0
            ctrl &= ~(pwm_en << pwm_prescaler_shift);

            if (enabled)
                ctrl |= pwm_en;

            pwm_write(pwm_ctrl, ctrl);
        }
    } // namespace

    void prepare() {
        astia::plat::sun4i::ccu::enable_pio();

        // PWM pin and the two panel control lines.
        set_mux(pio_bank_b, pwm_pin, 2);
        set_output(pio_bank_h, backlight_pin);
        set_output(pio_bank_h, power_pin);

        // Power the panel, keep the backlight off until the raster runs.
        set_data(pio_bank_h, power_pin, true);
        set_data(pio_bank_h, backlight_pin, false);

        pwm_set_duty(0);
        pwm_enable(false);

        delay_ms(power_settle_ms);
    }

    void set_backlight(u32 percent) {
        if (percent > 100)
            percent = 100;

        const u32 duty = (pwm_period * percent + 50) / 100;

        pwm_set_duty(duty);
        pwm_enable(percent != 0);

        set_data(pio_bank_h, backlight_pin, percent != 0);
    }

    void enable() {
        delay_ms(raster_settle_ms);

        set_backlight(100);
    }

    void backlight_off() {
        set_backlight(0);

        delay_ms(backlight_settle_ms);
    }

    void disable() {
        // t4: the raster has already stopped, but the panel's own charge
        // needs a frame time to collapse before VDD goes away.
        delay_ms(raster_to_power_ms);

        set_data(pio_bank_h, power_pin, false);

        delay_ms(power_off_settle_ms);
    }
} // namespace astia::plat::sun4i::panel
