#include "timer.hpp"

#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/timer.hpp>

#include "csr.hpp"
#include "sbi.hpp"
#include "smp.hpp"

namespace astia::arch::riscv64::timer {
    static timer_detail::comparator_deadline pending_deadlines[smp::max_harts]{};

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
        u64 value = 0;

        __asm__ volatile("rdtime %0" : "=r"(value));

        return value;
    }

    void set_interval(u64 ticks) {
        const u32 frequency   = boot_timer.frequency_hz;
        u64       interval_ns = 0;

        if (frequency == 0 || !timer_ticks_to_ns(ticks, frequency, interval_ns)) {
            const u32 index = ::astia::arch::cpu::current_index();

            if (index < smp::max_harts)
                pending_deadlines[index].fired();

            sbi::set_timer(read_time() + ticks);

            return;
        }

        const u64 now      = ::astia::arch::timer_ns();
        const u64 deadline = now > ~u64{0} - interval_ns ? ~u64{0} : now + interval_ns;

        ::astia::arch::arm_next_event(deadline);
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
} // namespace astia::arch::riscv64::timer

namespace astia::arch {
    namespace {
        timer_hook periodic_hook = nullptr;
    } // namespace

    u64 timer_ticks() {
        const astia::arch::timers::timer_source& source =
            astia::arch::riscv64::timer::boot_timer;

        return source.counter(source.context) - astia::arch::riscv64::timer::boot_start;
    }

    u32 timer_hz() {
        return astia::arch::riscv64::timer::boot_timer.frequency_hz;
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
        u64 value = 0;

        __asm__ volatile("rdcycle %0" : "=r"(value));

        return value;
    }

    void arm_next_event(u64 deadline_ns) {
        // The pending comparator is shared between interrupt and process contexts;
        // the guard is a no-op when already inside the timer interrupt.
        arch::interrupt_guard gate;

        astia::arch::timers::timer_source& source =
            astia::arch::riscv64::timer::boot_timer;

        if (source.arm == nullptr || source.frequency_hz == 0)
            return;

        const u64 now_ns = timer_ns();

        // An expired pending deadline means its interrupt has not run yet
        // (possibly because interrupts are masked). Reprogramming a later
        // timer would clear the pending tick, so preserve it unless the new
        // deadline is even earlier.
        const u32 index = cpu::current_index();

        if (index >= riscv64::smp::max_harts)
            return;

        const auto decision =
            riscv64::timer::pending_deadlines[index].arm(now_ns, deadline_ns);

        if (!decision.program)
            return;

        const u64 target = decision.deadline;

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
        constexpr u64 sstatus_spp      = u64{1} << 8;

        const bool from_user = (riscv64::csr::read_sstatus() & sstatus_spp) == 0;

        // The comparator fired, so nothing is pending. Reset before the hook:
        // the hook may arm a core timer, and the tick re-arm will then select
        // the earlier of the two deadlines.
        const u32 index = cpu::current_index();

        if (index < riscv64::smp::max_harts)
            riscv64::timer::pending_deadlines[index].fired();

        if (periodic_hook != nullptr)
            periodic_hook(from_user);

        arm_next_event(timer_ns() + tick_interval_ns);
    }
} // namespace astia::arch
