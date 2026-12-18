#include "timer.hpp"

namespace astia::arch::aarch64::timer {
    namespace {
        void isb() {
            __asm__ volatile("isb" : : : "memory");
        }

        [[nodiscard]] u32 read_frequency() {
            u64 value = 0;

            __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(value));

            return static_cast<u32>(value);
        }

        [[nodiscard]] u64 read_count() {
            u64 value = 0;

            __asm__ volatile("mrs %0, cntpct_el0" : "=r"(value));

            return value;
        }

        void write_control(u32 value) {
            __asm__ volatile("msr cntp_ctl_el0, %0" : : "r"(u64{value}) : "memory");
            isb();
        }

        void write_tval(u32 value) {
            __asm__ volatile("msr cntp_tval_el0, %0" : : "r"(u64{value}) : "memory");
            isb();
        }

        void write_compare(u64 value) {
            __asm__ volatile("msr cntp_cval_el0, %0" : : "r"(value) : "memory");
            isb();
        }

        /// Comparator value of the next periodic expiry.  Re-arming advances
        /// it by exactly one period, so handler latency never accumulates.
        u64 next_compare = 0;

        /// Next parked-operation deadline, or 0 when none is armed.  It can
        /// be earlier than the periodic tick; the comparator takes the min.
        u64 event_compare = 0;

        void program_compare() {
            u64 compare = next_compare;

            if (event_compare != 0 && (compare == 0 || event_compare < compare))
                compare = event_compare;

            if (compare != 0)
                write_compare(compare);
        }
    } // namespace

    const char* describe(error value) {
        switch (value) {
        case error::none:
            return "none";
        case error::frequency_zero:
            return "frequency-zero";
        case error::interval_unrepresentable:
            return "interval-unrepresentable";
        }

        return "unknown";
    }

    error arm_interval(u32 ticks, u32& control) {
        if (!valid_interval(ticks))
            return error::interval_unrepresentable;

        const u64 now = read_count();

        if (next_compare == 0) {
            next_compare = now + ticks;
        }
        else {
            next_compare += ticks;

            // The handler ran more than a period late: skip the missed
            // periods instead of firing a burst of back-to-back interrupts.
            if (next_compare <= now)
                next_compare = now + ticks;
        }

        write_control(ctl_disabled_masked);
        program_compare();
        write_control(ctl_enable);

        control = read_control();

        return error::none;
    }

    error start_periodic(periodic_result& result) {
        const u32 frequency = read_frequency();
        u32       ticks     = 0;

        if (!interval_ticks(frequency, tick_interval_ms, ticks))
            return frequency == 0 ? error::frequency_zero
                                  : error::interval_unrepresentable;

        const u64 start_ms = now_ms();

        begin_timekeeping(start_ms);

        u32 control = 0;

        const error arm_error = arm_interval(ticks, control);

        if (arm_error != error::none) {
            timekeeping.active = false;

            return arm_error;
        }

        result = periodic_result{frequency, ticks, control, start_ms};

        return error::none;
    }

    void stop_periodic() {
        timekeeping.active = false;

        disable_and_clear();
    }

    void disable_and_clear() {
        write_control(ctl_disabled_masked);
        write_tval(tval_max_positive);

        next_compare  = 0;
        event_compare = 0;
    }

    u32 read_control() {
        u64 value = 0;

        __asm__ volatile("mrs %0, cntp_ctl_el0" : "=r"(value));

        return static_cast<u32>(value);
    }

    u64 now_ns() {
        u64 ns = 0;

        if (!count_to_ns(read_count(), read_frequency(), ns))
            return 0;

        return ns;
    }

    u32 resolution_ns() {
        const u32 frequency = read_frequency();
        if (frequency == 0)
            return 0;

        return static_cast<u32>((nanoseconds_per_second + frequency - 1) / frequency);
    }

    void arm_next_event(u64 deadline_ns) {
        const u32 frequency = read_frequency();
        if (frequency == 0)
            return;

        const u64 now_count = read_count();

        u64 target = 0;

        if (deadline_ns != 0)
            target = (deadline_ns / nanoseconds_per_second) * frequency +
                     ((deadline_ns % nanoseconds_per_second) * frequency) /
                         nanoseconds_per_second;

        const bool pending = event_compare > now_count;

        if (target == 0)
            event_compare = 0;
        else if (!pending || target < event_compare)
            event_compare = target;

        program_compare();
    }

    u64 now_ms() {
        u64 ms = 0;

        if (!count_to_ms(read_count(), read_frequency(), ms))
            return 0;

        return ms;
    }

    timers::timer_source timer_source_descriptor() {
        timers::timer_source source{};

        source.frequency_hz       = read_frequency();
        source.counter_mask       = ~u64{0};
        source.max_interval_ticks = ~u64{0} >> 1;
        source.counter            = [](void*) { return read_count(); };
        source.arm                = [](void*, u64 relative_ticks) {
            if (relative_ticks == 0)
                return;

            const u64  now     = read_count();
            const u64  target  = now + relative_ticks;
            const bool pending = event_compare > now;

            if (!pending || target < event_compare)
                event_compare = target;

            program_compare();
        };

        return source;
    }
} // namespace astia::arch::aarch64::timer
