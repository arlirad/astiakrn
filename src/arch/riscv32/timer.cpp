#include "timer.hpp"

#include <astia/arch/cpu.hpp>
#include <astia/arch/timer.hpp>
#include <astia/log.hpp>

#include "csr.hpp"
#include "sbi.hpp"

namespace astia::arch::riscv32::timer {
    namespace {
        u64 source_counter(void*) {
            return read_time();
        }

        void source_arm(void*, u64 relative_ticks) {
            sbi::set_timer(read_time() + relative_ticks);
        }
    } // namespace

    astia::arch::timers::timer_source boot_timer{
        0, ~u64{0}, (u64{1} << 63) - 1, nullptr, source_counter, source_arm, nullptr};

    u64 boot_start = 0;

    u64 read_time() {
        u32 high  = 0;
        u32 low   = 0;
        u32 again = 0;

        // The low word may wrap between the two reads; repeat until the high
        // word is stable around the captured low word.
        do {
            __asm__ volatile("rdtimeh %0" : "=r"(high));
            __asm__ volatile("rdtime %0" : "=r"(low));
            __asm__ volatile("rdtimeh %0" : "=r"(again));
        } while (high != again);

        return (u64{high} << 32) | low;
    }

    void set_interval(u64 ticks) {
        sbi::set_timer(read_time() + ticks);
    }

    void enable_interrupt() {
        csr::set_sie(supervisor_timer_interrupt);
        csr::enable_interrupts();
    }

    void disable_interrupt() {
        csr::clear_sie(supervisor_timer_interrupt);
        csr::disable_interrupts();
    }

    void set_frequency(u32 frequency_hz) {
        boot_timer.frequency_hz = frequency_hz;
        boot_start              = read_time();
    }
} // namespace astia::arch::riscv32::timer

namespace astia::arch {
    namespace {
        timer_hook periodic_hook = nullptr;

        // The comparator holds one deadline; a later arm overwrites an
        // earlier pending one.  Track it to catch exactly that.
        u64 pending_deadline = 0;
    } // namespace

    u64 timer_ticks() {
        const astia::arch::timers::timer_source& source =
            astia::arch::riscv32::timer::boot_timer;

        return source.counter(source.context) - astia::arch::riscv32::timer::boot_start;
    }

    u32 timer_hz() {
        return astia::arch::riscv32::timer::boot_timer.frequency_hz;
    }

    u64 timer_ns() {
        u64 ns = 0;

        if (!timer_ticks_to_ns(timer_ticks(), timer_hz(), ns))
            return 0;

        return ns;
    }

    u32 timer_resolution_ns() {
        const u32 frequency = timer_hz();
        if (frequency == 0)
            return 0;

        return static_cast<u32>((nanoseconds_per_second + frequency - 1) / frequency);
    }

    u64 cycle_counter() {
        u32 value = 0;

        __asm__ volatile("rdcycle %0" : "=r"(value));

        return value;
    }

    void arm_next_event(u64 deadline_ns) {
        // pending_deadline is shared between interrupt and process contexts;
        // the guard is a no-op when already inside the timer interrupt.
        arch::interrupt_guard gate;

        astia::arch::timers::timer_source& source =
            astia::arch::riscv32::timer::boot_timer;

        if (source.arm == nullptr || source.frequency_hz == 0)
            return;

        const u64 now_ns = timer_ns();

        // One comparator register: a later arm must not postpone an earlier
        // pending deadline, or a long TCP timer starves the periodic tick.
        // An already-expired pending deadline means the timer interrupt has
        // not run yet (it may be masked): reprogramming a later value would
        // clear it and postpone the tick, so leave the comparator alone
        // unless the new deadline is even earlier.
        if (pending_deadline != 0 && pending_deadline <= now_ns &&
            deadline_ns > pending_deadline)
            return;

        const u64 target = riscv32::timer::next_comparator_deadline(pending_deadline,
                                                                    now_ns, deadline_ns);

        pending_deadline = target;

        u64 relative_ns = 1;

        if (target > now_ns)
            relative_ns = target - now_ns;

        u64 ticks = 0;

        if (!timer_ns_to_ticks(relative_ns, source.frequency_hz, ticks))
            return;

        const u64 longest = timer_max_interval(source);

        if (ticks == 0)
            ticks = 1;

        if (longest != 0 && ticks > longest)
            ticks = longest;

        source.arm(source.context, ticks);
    }

    timer_source current_timer_source() {
        return timer_source::generic;
    }

    bool register_timer_hook(timer_hook hook) {
        if (periodic_hook != nullptr)
            return false;

        periodic_hook = hook;

        return true;
    }

    void timer_dispatch() {
        constexpr u64 tick_interval_ns = 10'000'000;
        constexpr u32 sstatus_spp      = u32{1} << 8;

        const bool from_user = (riscv32::csr::read_sstatus() & sstatus_spp) == 0;

        // The comparator fired: nothing is pending any more.  Reset before
        // the hook, which may arm an earlier deadline of its own - the tick
        // re-arm then takes the minimum instead of overwriting it.
        pending_deadline = 0;

        if (periodic_hook != nullptr)
            periodic_hook(from_user);

        arm_next_event(timer_ns() + tick_interval_ns);
    }
} // namespace astia::arch
