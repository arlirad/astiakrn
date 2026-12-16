#include "timer.hpp"

#include "cpu.hpp"
#include "exception.hpp"

namespace astia::arch::mips::timer {
    namespace {
        using namespace astia::arch::mips::exception;

        u32 current_interval = 0;
    } // namespace

    void arm_periodic(u32 interval) {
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
    }

    u32 interval() {
        return current_interval;
    }
} // namespace astia::arch::mips::timer
