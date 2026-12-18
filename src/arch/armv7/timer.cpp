#include "timer.hpp"

#include <astia/atomic.hpp>

namespace astia::arch::armv7::timer {
    namespace {
        astia::arch::timers::timer_source installed_source{};

        // Install states: a source is claimed exactly once, then published.
        // Readers acquire the ready state before they touch the descriptor,
        // so no one can observe a half-copied source.
        constexpr u32 install_empty   = 0;
        constexpr u32 install_claimed = 1;
        constexpr u32 install_ready   = 2;

        astia::atomic<u32> install_state{install_empty};
    } // namespace

    bool install_source(const astia::arch::timers::timer_source& descriptor) {
        if (descriptor.frequency_hz == 0 || descriptor.counter == nullptr)
            return false;

        u32 expected = install_empty;

        if (!install_state.compare_exchange_strong(
                expected, install_claimed, memory_order::acq_rel, memory_order::acquire))
            return false;

        // The source can no longer be replaced: publish the whole descriptor
        // before any reader may observe it as ready.
        installed_source = descriptor;

        install_state.store(install_ready, memory_order::release);

        return true;
    }

    const astia::arch::timers::timer_source& source() {
        // Never expose the raw slot before install_source() published it: a
        // reader racing the install (or running before boot code installed a
        // source) would otherwise see a half-copied descriptor.  Hand out a
        // zeroed one instead, which every caller already treats as "no
        // source" (nullptr callbacks, zero frequency).
        static const astia::arch::timers::timer_source uninstalled{};

        if (!available())
            return uninstalled;

        return installed_source;
    }

    bool available() {
        if (install_state.load(memory_order::acquire) != install_ready)
            return false;

        return installed_source.frequency_hz != 0 && installed_source.counter != nullptr;
    }

    u64 count() {
        if (!available())
            return 0;

        return installed_source.counter(installed_source.context);
    }

    u32 frequency() {
        return available() ? installed_source.frequency_hz : 0;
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
