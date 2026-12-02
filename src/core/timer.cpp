#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/timer.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/timer.hpp>

namespace astia::core {
    namespace {
        constexpr u32 max_timers = 32;

        enum class timer_state : u8 {
            free,
            armed,
            running,
        };

        struct timer_entry {
            void* owner             = nullptr;
            void (*callback)(void*) = nullptr;
            u64         deadline    = 0;
            u64         sequence    = 0;
            timer_state state       = timer_state::free;
        };

        timer_entry    timers[max_timers]{};
        core::spinlock timer_lock;
        u64            next_sequence = 1;

        u64 sequence_after(u64 value) {
            ++value;

            return value == 0 ? 1 : value;
        }
    } // namespace

    bool detail::arm_timer_callback(void* owner, void (*callback)(void*), u64 ticks) {
        if (owner == nullptr || callback == nullptr || ticks == 0)
            return false;

        if (arch::timer_hz() == 0)
            return false;

        arch::interrupt_spinlock_guard guard(timer_lock);

        for (timer_entry& entry : timers) {
            if (entry.state != timer_state::free)
                continue;

            entry.owner    = owner;
            entry.callback = callback;
            entry.deadline = arch::timer_ticks() + ticks;
            entry.sequence = next_sequence;
            entry.state    = timer_state::armed;

            next_sequence = sequence_after(next_sequence);

            return true;
        }

        return false;
    }

    bool detail::disarm_timer(void* owner) {
        if (owner == nullptr)
            return false;

        arch::interrupt_spinlock_guard guard(timer_lock);

        for (timer_entry& entry : timers) {
            if (entry.state == timer_state::free || entry.owner != owner)
                continue;

            if (entry.state == timer_state::armed) {
                entry = {};

                return true;
            }

            return false;
        }

        return false;
    }

    bool detail::quiesce_timer(void* owner) {
        if (owner == nullptr)
            return false;

        bool found = false;

        while (true) {
            bool running = false;

            {
                arch::interrupt_spinlock_guard guard(timer_lock);

                for (timer_entry& entry : timers) {
                    if (entry.state == timer_state::free || entry.owner != owner)
                        continue;

                    found = true;

                    if (entry.state == timer_state::armed) {
                        entry = {};

                        continue;
                    }

                    running = true;
                }
            }

            if (!running)
                return found;

            arch::cpu::relax();
        }
    }

    void run_timers(u64 now) {
        void (*callbacks[max_timers])(void*) = {};
        void* owners[max_timers]             = {};

        u64 sequences[max_timers] = {};

        u32 count = 0;

        {
            arch::interrupt_spinlock_guard guard(timer_lock);

            for (timer_entry& entry : timers) {
                if (entry.state != timer_state::armed || entry.deadline > now)
                    continue;

                callbacks[count] = entry.callback;
                owners[count]    = entry.owner;
                sequences[count] = entry.sequence;

                ++count;

                // Keep the entry in `running` until the callback returns: a
                // concurrent quiesce_timer must observe the dequeued callback
                // and wait for it, even before the callback has started.
                entry.callback = nullptr;
                entry.state    = timer_state::running;
            }
        }

        for (u32 index = 0; index < count; ++index) {
            callbacks[index](owners[index]);

            {
                arch::interrupt_spinlock_guard guard(timer_lock);

                for (timer_entry& entry : timers) {
                    if (entry.state != timer_state::running ||
                        entry.owner != owners[index] ||
                        entry.sequence != sequences[index])
                        continue;

                    entry = {};

                    break;
                }
            }
        }
    }
} // namespace astia::core
