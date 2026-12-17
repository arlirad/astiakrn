#include "timer.hpp"

namespace astia::arch::armv7::timer {
    namespace {
        constexpr u32 physical_timer_control_enable = 1u << 0;

        /// CNTP_TVAL is a signed 32-bit down-counter: a value with bit 31 set
        /// is already expired.  The largest deadline we can program is thus
        /// INT32_MAX ticks away; anything further out is clamped and the
        /// periodic tick re-checks it.
        constexpr u32 max_physical_interval = 0x7fffffffu;
    } // namespace

    u32 frequency() {
        u32 value = 0;

        __asm__ volatile("mrc p15, 0, %0, c14, c0, 0" : "=r"(value));

        return value;
    }

    u64 physical_count() {
        u32 low  = 0;
        u32 high = 0;

        __asm__ volatile("mrrc p15, 0, %0, %1, c14" : "=r"(low), "=r"(high));

        return (static_cast<u64>(high) << 32) | low;
    }

    void set_physical_interval(u32 ticks) {
        __asm__ volatile("mcr p15, 0, %0, c14, c2, 0" : : "r"(ticks) : "memory");
    }

    void enable_physical_interrupt() {
        __asm__ volatile("mcr p15, 0, %0, c14, c2, 1"
                         :
                         : "r"(physical_timer_control_enable)
                         : "memory");
    }

    void disable_physical_interrupt() {
        __asm__ volatile("mcr p15, 0, %0, c14, c2, 1" : : "r"(0) : "memory");
    }

    void set_physical_compare(u64 deadline) {
        // AArch32 reaches CNTP_CVAL only through a 64-bit MCRR write (ARM ARM:
        // MCRR p15, 0, Rt, Rt2, c14).  QEMU's generic timer does not implement
        // that write and raises the undefined-instruction exception on its
        // ARMv7-A models, so program CNTP_TVAL instead: writing it sets
        // CNTP_CVAL = CNTPCT + TVAL, the same result the MCRR write has.
        const u64 now   = physical_count();
        const u64 delta = deadline > now ? deadline - now : 0;

        set_physical_interval(delta > max_physical_interval ? max_physical_interval
                                                            : static_cast<u32>(delta));
    }

    u64 physical_compare() {
        // CNTP_CVAL has no AArch32 read encoding - MRRC p15, 0, Rt, Rt2, c14
        // reads CNTPCT - so reconstruct it from the counter and the remaining
        // ticks in the down-counter (sign-extended, as CNTP_TVAL is signed).
        u32 remaining = 0;

        __asm__ volatile("mrc p15, 0, %0, c14, c2, 0" : "=r"(remaining));

        return physical_count() + static_cast<u64>(static_cast<int>(remaining));
    }
} // namespace astia::arch::armv7::timer
