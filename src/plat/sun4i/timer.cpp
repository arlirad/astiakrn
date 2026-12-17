#include "board.hpp"
#include "sun4i_timer.hpp"

namespace astia::plat::sun4i::timer {
    namespace {
        constexpr u32 irq_enable  = 0x00;
        constexpr u32 irq_status  = 0x04;
        constexpr u32 timer0_ctrl = 0x10;
        constexpr u32 timer0_intv = 0x14;
        constexpr u32 timer0_cur  = 0x18;
        constexpr u32 timer1_ctrl = 0x20;
        constexpr u32 timer1_intv = 0x24;
        constexpr u32 timer1_cur  = 0x28;

        // Timer control bits: enable, reload, clock source select and the
        // one-shot mode bit.  Continuous mode leaves MODE clear; the timer
        // reloads the interval on every expiry.  On the A10 the source field
        // selects OSC24M (QEMU's cubieboard model wires source 1 to 24 MHz,
        // source 0 is the 32 kHz oscillator).
        constexpr u32 ctrl_enable       = 1u << 0;
        constexpr u32 ctrl_reload       = 1u << 1;
        constexpr u32 ctrl_clock_24m    = 1u << 2;
        constexpr u32 ctrl_mode_oneshot = 1u << 7;
        constexpr u32 timer0_status     = 1u << 0;
        constexpr u32 timer0_irq_bit    = 1u << 0;

        constexpr u64 counter_mask = 0xffffffffull;

        volatile u32* register_at(u32 offset) {
            return reinterpret_cast<volatile u32*>(timer_base + offset);
        }

        /// Inverted free-running Timer1 count: the timer counts down at
        /// OSC24M, so the complement is monotonic modulo 2^32.
        u64 pit_counter(void*) {
            return ~static_cast<u64>(*register_at(timer1_cur)) & counter_mask;
        }

        /// One-shot arm on Timer0.  The arch policy already clamps the
        /// interval; the interval register is 32-bit.
        void pit_arm(void*, u64 relative_ticks) {
            *register_at(timer0_intv) = static_cast<u32>(relative_ticks);
            *register_at(timer0_ctrl) =
                ctrl_enable | ctrl_reload | ctrl_clock_24m | ctrl_mode_oneshot;
        }

        void pit_ack(void*) {
            *register_at(irq_status) = timer0_status;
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

    astia::arch::timers::timer_source source() {
        // Free-running 32-bit down-counter: the inverted value is the
        // monotonic source, so its frequency is the 24 MHz timer clock.
        // Start it only once: a second source() call must not reset the
        // counter and break monotonicity.
        if ((*register_at(timer1_ctrl) & ctrl_enable) == 0) {
            *register_at(timer1_intv) = 0xffffffffu;
            *register_at(timer1_ctrl) = ctrl_enable | ctrl_reload | ctrl_clock_24m;
        }

        astia::arch::timers::timer_source result{};

        result.frequency_hz       = timer_clock_hz;
        result.counter_mask       = counter_mask;
        result.max_interval_ticks = (counter_mask >> 1) + 1; // half the 32-bit range
        result.counter            = pit_counter;
        result.arm                = pit_arm;
        result.ack                = pit_ack;

        return result;
    }
} // namespace astia::plat::sun4i::timer
