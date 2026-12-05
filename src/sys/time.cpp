#include "time.hpp"

#include <astia/arch/interrupts.hpp>
#include <astia/atomic.hpp>

namespace astia::sys {
    namespace {
        /// Unix seconds at the last anchor tick; realtime_now() adds the
        /// monotonic ticks elapsed since.  Written once from the init step,
        /// read from every CPU.
        atomic<i64> realtime_base{realtime_epoch_fallback_sec};
    } // namespace

    void set_realtime_epoch(i64 seconds) {
        const i64 elapsed = static_cast<i64>(arch::timer_ns() / nanoseconds_per_second);

        realtime_base.store(seconds - elapsed, memory_order::release);
    }

    /// Shared timer-source boundary retained after the clock syscall handlers
    /// moved to their canonical files under sys/syscalls.
    bool realtime_now(u64& sec, u64& nsec) {
        if (arch::timer_hz() == 0)
            return false;

        const u64 ns  = arch::timer_ns();
        const i64 now = realtime_base.load(memory_order::acquire) +
                        static_cast<i64>(ns / nanoseconds_per_second);

        if (now < 0)
            return false;

        sec  = static_cast<u64>(now);
        nsec = ns % nanoseconds_per_second;

        return true;
    }
} // namespace astia::sys
