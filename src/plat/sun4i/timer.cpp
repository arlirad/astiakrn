#include "board.hpp"
#include "sun4i_timer.hpp"

namespace astia::plat::sun4i::timer {
    namespace {
        constexpr u32 irq_enable  = 0x00;
        constexpr u32 irq_status  = 0x04;
        constexpr u32 timer0_ctrl = 0x10;
        constexpr u32 timer0_intv = 0x14;
        constexpr u32 timer0_cur  = 0x18;

        // Timer0 control bits: enable, reload, clock source select and the
        // one-shot mode bit.  Continuous mode leaves MODE clear; the timer
        // reloads the interval on every expiry.  On the A10 the source field
        // selects OSC24M (QEMU's cubieboard model wires source 1 to 24 MHz,
        // source 0 is the 32 kHz oscillator).
        constexpr u32 ctrl_enable    = 1u << 0;
        constexpr u32 ctrl_reload    = 1u << 1;
        constexpr u32 ctrl_clock_24m = 1u << 2;
        constexpr u32 timer0_status  = 1u << 0;
        constexpr u32 timer0_irq_bit = 1u << 0;

        volatile u32* register_at(u32 offset) {
            return reinterpret_cast<volatile u32*>(timer_base + offset);
        }
    } // namespace

    void initialize(u32 interval_ticks) {
        stop();

        *register_at(timer0_intv) = interval_ticks;
        *register_at(irq_status)  = timer0_status;
        *register_at(irq_enable) |= timer0_irq_bit;
    }

    void start() {
        auto* control = register_at(timer0_ctrl);

        *control = ctrl_enable | ctrl_reload | ctrl_clock_24m;
    }

    void stop() {
        *register_at(timer0_ctrl) = 0;
    }

    void clear_irq() {
        *register_at(irq_status) = timer0_status;
    }

    u32 current() {
        return *register_at(timer0_cur);
    }

    u32 control() {
        return *register_at(timer0_ctrl);
    }

    u32 interval() {
        return *register_at(timer0_intv);
    }

    u32 status() {
        return *register_at(irq_status);
    }
} // namespace astia::plat::sun4i::timer
