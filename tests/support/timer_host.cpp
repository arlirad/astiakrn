#include "timer_host.hpp"

#include <astia/arch/timer.hpp>
#include <astia/core/timer.hpp>

namespace astia::test_timer {
    struct entry {
        void* owner             = nullptr;
        void (*callback)(void*) = nullptr;
        u64  deadline           = 0;
        bool used               = false;
    };

    inline constexpr u32 capacity = 32;

    entry entries[capacity]{};
    u64   now = 0;
} // namespace astia::test_timer

namespace astia::arch {
    u64 timer_ticks() {
        return test_timer::now;
    }

    u32 timer_hz() {
        return 1000;
    }

    u64 timer_ticks();

    u64 timer_ns() {
        const u32 hz = timer_hz();

        return hz == 0 ? 0 : (timer_ticks() * 1'000'000'000ull) / hz;
    }

    u32 timer_resolution_ns() {
        const u32 hz = timer_hz();

        return hz == 0 ? 0 : (1'000'000'000u + hz - 1) / hz;
    }
} // namespace astia::arch

namespace astia::core::detail {
    bool arm_timer_callback(void* owner, void (*callback)(void*), u64 nanoseconds) {
        if (owner == nullptr || callback == nullptr || nanoseconds == 0)
            return false;

        // The host timer counts milliseconds (timer_hz() == 1000); the
        // callback API takes nanoseconds.
        const u32 hz          = arch::timer_hz();
        const u64 ns_per_tick = hz == 0 ? 1 : 1000000000ull / hz;

        u64 ticks = (nanoseconds + ns_per_tick - 1) / ns_per_tick;

        if (ticks == 0)
            ticks = 1;

        for (auto& entry : test_timer::entries) {
            if (entry.used)
                continue;

            entry.owner    = owner;
            entry.callback = callback;
            entry.deadline = test_timer::now + ticks;
            entry.used     = true;

            return true;
        }

        return false;
    }

    bool disarm_timer(void* owner) {
        if (owner == nullptr)
            return false;

        for (auto& entry : test_timer::entries) {
            if (!entry.used || entry.owner != owner)
                continue;

            entry = {};

            return true;
        }

        return false;
    }

    bool quiesce_timer(void* owner) {
        // Host callbacks run synchronously from timer_advance(), so disarming
        // is enough: no callback can be running concurrently.
        return disarm_timer(owner);
    }
} // namespace astia::core::detail

namespace astia::test {
    void timer_reset() {
        for (auto& entry : test_timer::entries) {
            entry = {};
        }

        test_timer::now = 0;
    }

    void timer_advance(u64 ticks) {
        test_timer::now += ticks;

        bool fired = true;

        while (fired) {
            fired = false;

            for (auto& entry : test_timer::entries) {
                if (!entry.used || entry.deadline > test_timer::now)
                    continue;

                const auto copy = entry;

                entry = {};
                fired = true;

                if (copy.callback != nullptr)
                    copy.callback(copy.owner);

                break;
            }
        }
    }
} // namespace astia::test
