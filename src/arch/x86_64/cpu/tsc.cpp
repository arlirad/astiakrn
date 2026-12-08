#include <astia/arch/x86_64/tsc.hpp>
#include <astia/log.hpp>

#include "pit.hpp"

// Invariant TSC clocksource.  The LAPIC calibration window also measures
// the TSC; when the LAPIC is unavailable, calibrate_pit() uses a PIT
// one-shot.  Reads are a single RDTSC, so log/clock paths avoid MMIO.

using logs = astia::log::context<"arch">::child<"tsc">;

namespace astia::arch::x86_64::tsc {
    namespace {
        u64 frequency = 0;
        u64 epoch     = 0;

        bool invariant_tsc() {
            u32 eax = 0;
            u32 ebx = 0;
            u32 ecx = 0;
            u32 edx = 0;

            asm volatile("cpuid"
                         : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                         : "a"(1), "c"(0));

            if ((edx & (1u << 4)) == 0) // TSC present
                return false;

            asm volatile("cpuid"
                         : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                         : "a"(0x80000000), "c"(0));

            if (eax < 0x80000007)
                return false;

            asm volatile("cpuid"
                         : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
                         : "a"(0x80000007), "c"(0));

            return (edx & (1u << 8)) != 0; // invariant TSC
        }
    } // namespace

    u64 read() {
        u32 low  = 0;
        u32 high = 0;

        asm volatile("lfence; rdtsc" : "=a"(low), "=d"(high) : : "memory");

        return (static_cast<u64>(high) << 32) | low;
    }

    void calibrate(u64 elapsed_ns, u64 start, u64 end) {
        if (!invariant_tsc()) {
            logs::warning("invariant bit absent; using HPET/tick");

            return;
        }

        if (elapsed_ns == 0 || end <= start)
            return;

        const u64 delta = end - start;
        const u64 hz    = (delta * 1'000'000'000ull) / elapsed_ns;

        if (hz == 0)
            return;

        frequency = hz;
        epoch     = start;

        logs::info("hz=%llu", static_cast<unsigned long long>(frequency));
    }

    bool calibrate_pit() {
        constexpr u32 span  = pit::input_hz / 20; // ~50 ms
        const u64     start = read();

        pit::start_one_shot(span);

        while (pit::read_count() != 0) {
            asm volatile("pause" ::: "memory");
        }

        const u64 end = read();

        calibrate((static_cast<u64>(span) * 1'000'000'000ull) / pit::input_hz, start,
                  end);

        return available();
    }

    bool available() {
        return frequency != 0;
    }

    u64 frequency_hz() {
        return frequency;
    }

    u64 uptime_ns() {
        if (frequency == 0)
            return 0;

        const u64 delta = read() - epoch;

        return (delta / frequency) * 1'000'000'000ull +
               ((delta % frequency) * 1'000'000'000ull) / frequency;
    }
} // namespace astia::arch::x86_64::tsc
