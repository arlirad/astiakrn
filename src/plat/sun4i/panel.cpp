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
        constexpr u32 pwm_active          = 1u << 5;
        constexpr u32 pwm_clk_gate        = 1u << 6;
        constexpr u32 pwm_prescaler_shift = 0;

        // 24 MHz / (prescaler 0 = divide by 1) / 2000 = 12 kHz, the FEX's
        // backlight frequency.  The period register holds the last counter
        // value, so 2000 cycles is period 1999.
        constexpr u32 pwm_period = 1999;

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

        [[maybe_unused]] void pwm_set_duty(u32 duty) {
            if (duty > pwm_period)
                duty = pwm_period;

            pwm_write(pwm_ch0, (pwm_period << 16) | duty);
        }

        [[maybe_unused]] void pwm_enable(bool enabled) {
            u32 ctrl = pwm_read(pwm_ctrl);

            ctrl |= pwm_clk_gate | pwm_active;
            ctrl &= ~(0xfu << pwm_prescaler_shift); // prescaler 0
            ctrl &= ~(pwm_en << pwm_prescaler_shift);

            if (enabled)
                ctrl |= pwm_en;

            pwm_write(pwm_ctrl, ctrl);
        }
    } // namespace

    void prepare() {
        astia::plat::sun4i::ccu::enable_pio();

        // Backlight PWM pin driven low: the backlight is dimmer with it
        // high, so the brightness input looks active-low.  PH7 is the enable.
        set_mux(pio_bank_b, pwm_pin, 1);
        set_data(pio_bank_b, pwm_pin, false);
        set_output(pio_bank_h, backlight_pin);
        set_output(pio_bank_h, power_pin);

        // Power the panel, keep the backlight off until the raster runs.
        set_data(pio_bank_h, power_pin, true);
        set_data(pio_bank_h, backlight_pin, false);
    }

    void set_backlight(u32 percent) {
        if (percent > 100)
            percent = 100;

        set_data(pio_bank_h, backlight_pin, percent != 0);
    }

    void enable() {
        set_backlight(100);
    }

    void disable() {
        set_backlight(0);
        set_data(pio_bank_h, power_pin, false);
    }
} // namespace astia::plat::sun4i::panel
