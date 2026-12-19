#include "timer_source.hpp"

#include <astia/arch/cpu.hpp>
#include <astia/atomic.hpp>

#include "board.hpp"
#include "intc.hpp"
#include "timer.hpp"

namespace astia::arch::sparc::timer {
    namespace {
        namespace platform = astia::plat::sparc_sun4m;

        timers::timer_source installed_source{};

        // Install states: a source is claimed exactly once, then published.
        constexpr u32 install_empty   = 0;
        constexpr u32 install_claimed = 1;
        constexpr u32 install_ready   = 2;

        astia::atomic<u32> install_state{install_empty};

        /// Monotonic period clock.  A Slavio limit write resets the counter,
        /// so `epoch` holds every period elapsing before the current
        /// programming and the hardware value is only the part since.
        u64  epoch         = 0;
        u32  limit_periods = 0;
        bool programmed    = false;
        bool started       = false;

        u32  tick_interval_ms = platform::timer::interrupt_interval_ms;
        u64  tick_periods     = 0;
        u64  next_tick        = 0;
        bool tick_valid       = false;
        u64  tick_total       = 0;

        u64  event_deadline = 0;
        bool event_valid    = false;

        struct counter_sample {
            u64  periods;
            bool reached;
        };

        counter_sample sample_counter() {
            const u32 raw = platform::timer::read_counter(platform::system_timer_base);

            return {(raw & platform::timer::limit_mask) >>
                        platform::timer::timer_period_shift,
                    (raw & 0x80000000u) != 0};
        }

        /// Elapsed periods.  Between a period expiring and its interrupt
        /// being dispatched the hardware counter has already wrapped; the
        /// limit's "reached" flag is the only evidence.  Report the end of
        /// the completed period then, so the clock never steps backwards
        /// (the interrupt accounts the period exactly once).
        u64 now_periods() {
            if (!programmed)
                return epoch;

            const counter_sample current = sample_counter();

            if (current.reached)
                return epoch + limit_periods;

            return epoch + current.periods;
        }

        /// Program a relative limit and fold the elapsed part of the old
        /// period into the epoch: the counter restarts at zero.
        void program(u32 periods) {
            if (programmed) {
                const counter_sample current = sample_counter();

                if (current.reached)
                    epoch += limit_periods;

                epoch += current.periods;
            }

            platform::timer::set_limit(platform::system_timer_base,
                                       periods << platform::timer::timer_period_shift);

            limit_periods = periods;
            programmed    = true;
        }

        u64 source_counter(void*) {
            return now_periods();
        }

        void source_arm(void*, u64 relative_ticks) {
            if (relative_ticks == 0)
                relative_ticks = 1;

            const u64 longest = platform::timer::max_periods;

            if (relative_ticks > longest)
                relative_ticks = longest;

            program(static_cast<u32>(relative_ticks));
        }
    } // namespace

    bool install_source(const timers::timer_source& descriptor) {
        if (descriptor.frequency_hz == 0 || descriptor.counter == nullptr)
            return false;

        u32 expected = install_empty;

        if (!install_state.compare_exchange_strong(
                expected, install_claimed, memory_order::acq_rel, memory_order::acquire))
            return false;

        installed_source = descriptor;

        install_state.store(install_ready, memory_order::release);

        return true;
    }

    const timers::timer_source& source() {
        static const timers::timer_source uninstalled{};

        if (install_state.load(memory_order::acquire) != install_ready)
            return uninstalled;

        return installed_source;
    }

    bool available() {
        const timers::timer_source& current = source();

        return current.frequency_hz != 0 && current.counter != nullptr;
    }

    timers::timer_source slavio_source() {
        timers::timer_source descriptor{};

        descriptor.frequency_hz       = 1000000000u / platform::timer::timer_period_ns;
        descriptor.counter_mask       = ~u64{0};
        descriptor.max_interval_ticks = platform::timer::max_periods;
        descriptor.counter            = source_counter;
        descriptor.arm                = source_arm;

        return descriptor;
    }

    bool start_periodic(u32 interval_ms) {
        if (interval_ms == 0 || !available())
            return false;

        if (started)
            return true;

        astia::arch::interrupt_guard gate;

        platform::intc::disable(platform::interrupt_master_base, 0x7fffffffu);
        platform::intc::set_target_cpu(platform::interrupt_master_base, 0);

        // The per-CPU timer is left asserting by the firmware; reading its
        // limit acknowledges the level-14 input.
        platform::timer::read_limit(platform::cpu_timer_base);

        epoch            = 0;
        programmed       = false;
        tick_interval_ms = interval_ms;
        tick_periods =
            static_cast<u64>(interval_ms) * 1000000u / platform::timer::timer_period_ns;
        next_tick      = tick_periods;
        tick_valid     = true;
        tick_total     = 0;
        event_valid    = false;
        event_deadline = 0;
        started        = true;

        program(static_cast<u32>(tick_periods));

        platform::intc::enable(platform::interrupt_master_base,
                               1u << platform::timer_irq_bit);

        return true;
    }

    void stop_periodic() {
        astia::arch::interrupt_guard gate;

        platform::intc::disable(platform::interrupt_master_base,
                                1u << platform::timer_irq_bit);
        platform::timer::set_limit(platform::system_timer_base, 0);

        started     = false;
        programmed  = false;
        tick_valid  = false;
        event_valid = false;
    }

    bool running() {
        return started;
    }

    u32 interval_ms() {
        return tick_interval_ms;
    }

    event interrupt() {
        if (!started)
            return event::none;

        // The IRQ dispatcher acknowledged the limit: the programmed period
        // has completed.  Fold it in; the counter then holds any overshoot
        // past the wrap.
        epoch += limit_periods;

        // The IRQ dispatcher acknowledged the limit, so `reached` is clear;
        // the raw counter is the overshoot past the wrap.  Do not re-read it
        // through now_periods(): the completed period is already folded in.
        const u64 now = epoch + sample_counter().periods;

        bool ticked = false;

        if (tick_valid && now >= next_tick) {
            const u64 missed = (now - next_tick) / tick_periods + 1;

            tick_total += missed;
            next_tick += missed * tick_periods;
            ticked = true;
        }

        bool deadline = false;

        if (event_valid && now >= event_deadline) {
            event_valid = false;
            deadline    = true;
        }

        if (ticked)
            return event::tick;

        return deadline ? event::deadline : event::none;
    }

    void rearm() {
        if (!started)
            return;

        const u64 now    = now_periods();
        u64       target = next_tick;

        if (event_valid && event_deadline < target)
            target = event_deadline;

        u64 delta = target > now ? target - now : 1;

        if (delta > platform::timer::max_periods)
            delta = platform::timer::max_periods;

        program(static_cast<u32>(delta));
    }

    u64 now_ns() {
        if (!started)
            return 0;

        return now_periods() * platform::timer::timer_period_ns;
    }

    u32 frequency_hz() {
        return source().frequency_hz;
    }

    u32 tick_hz() {
        return 1000u / tick_interval_ms;
    }

    u32 resolution_ns() {
        return platform::timer::timer_period_ns;
    }

    u64 ticks() {
        return tick_total;
    }

    void arm_next_event_ns(u64 deadline_ns) {
        if (!started || !available() || source().arm == nullptr)
            return;

        astia::arch::interrupt_guard gate;

        if (deadline_ns == 0) {
            event_valid = false;
        }
        else {
            const u64 current_ns = now_ns();
            const u64 relative_ns =
                deadline_ns > current_ns ? deadline_ns - current_ns : 1;
            u64 periods = 0;

            if (!timer_ns_to_ticks(relative_ns, frequency_hz(), periods))
                return;

            if (periods == 0)
                periods = 1;

            const u64 deadline = now_periods() + periods;

            if (!event_valid || deadline < event_deadline) {
                event_deadline = deadline;
                event_valid    = true;
            }
        }

        // Deliberately does not reprogram the comparator here: this runs in
        // arbitrary process context, and an interrupt that preempts a kernel
        // critical section is not window-budget safe yet.  The deadline is
        // folded in by rearm() at the next timer interrupt, which runs in the
        // trap dispatcher.
    }
} // namespace astia::arch::sparc::timer
