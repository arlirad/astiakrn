#include "timer.hpp"

#include "cpu.hpp"
#include "exception.hpp"

namespace astia::arch::mips::timer {
    namespace {
        using namespace astia::arch::mips::exception;

        u32 current_interval = 0;
        u64 tick_total       = 0;
        /// Nanoseconds elapsed before the last Count reset (arm_periodic
        /// restarts the CP0 counter, and timer_ns must stay monotonic).
        u64 epoch_ns = 0;
    } // namespace

    void arm_periodic(u32 interval) {
        epoch_ns = epoch_ns + static_cast<u64>(cpu::read_count()) * 10ull;

        current_interval = interval;

        cpu::write_count(0);
        cpu::write_compare(interval);

        const u32 status = cpu::read_status();

        cpu::write_status(status | (1u << status_im7_bit) | (1u << status_ie_bit));
    }

    void rearm() {
        cpu::write_compare(cpu::read_count() + current_interval);
    }

    void disable() {
        const u32 status = cpu::read_status();

        cpu::write_status(status & ~(1u << status_im7_bit));
        // Acknowledge a pending Compare match: re-enabling IM7 without a
        // rearm must not immediately re-interrupt.
        cpu::write_compare(cpu::read_count() + current_interval);
    }

    u32 interval() {
        return current_interval;
    }

    void note_tick() {
        tick_total = tick_total + 1;
    }

    u64 ticks() {
        return tick_total;
    }

    u64 now_ns() {
        return epoch_ns + static_cast<u64>(cpu::read_count()) * 10ull;
    }

    u32 resolution_ns() {
        return 10;
    }

    void arm_next_event_ns(u64 deadline_ns) {
        if (deadline_ns == 0)
            return;

        const u64 now    = now_ns();
        u64       counts = deadline_ns > now ? (deadline_ns - now) / 10ull : 1ull;

        if (counts == 0)
            counts = 1;

        cpu::write_compare(cpu::read_count() + static_cast<u32>(counts));
    }
} // namespace astia::arch::mips::timer
