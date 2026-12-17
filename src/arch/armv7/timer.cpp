#include "timer.hpp"

namespace astia::arch::armv7::timer {
    namespace {
        astia::arch::timers::timer_source installed_source{};
    } // namespace

    bool install_source(const astia::arch::timers::timer_source& descriptor) {
        if (descriptor.frequency_hz == 0 || descriptor.counter == nullptr)
            return false;

        installed_source = descriptor;

        return true;
    }

    const astia::arch::timers::timer_source& source() {
        return installed_source;
    }

    bool available() {
        return installed_source.frequency_hz != 0 && installed_source.counter != nullptr;
    }

    u64 count() {
        if (!available())
            return 0;

        return installed_source.counter(installed_source.context);
    }

    u32 frequency() {
        return installed_source.frequency_hz;
    }

    bool arm(u64 relative_ticks) {
        if (!available() || installed_source.arm == nullptr || relative_ticks == 0)
            return false;

        const u64 longest = timer_max_interval(installed_source);
        if (longest == 0)
            return false;

        // Read-to-ack sources must clear the pending status before the next
        // interval is programmed; the shared contract asks the policy to do
        // this rather than the arm callback itself.
        if (installed_source.ack != nullptr)
            installed_source.ack(installed_source.context);

        installed_source.arm(installed_source.context,
                             relative_ticks > longest ? longest : relative_ticks);

        return true;
    }
} // namespace astia::arch::armv7::timer
