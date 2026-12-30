#define ASTIA_TASK_TRACKING_IMPL
#include <astia/arch/cpu.hpp>
#include <astia/arch/platform.hpp>
#include <astia/core/task.hpp>

namespace astia::core::detail {
    namespace {
        constexpr u32 max_resume_depth = 16;

        struct cpu_task_state {
            task_link* active[max_resume_depth]{};
            task_link* saved_pump[max_resume_depth]{};
            u32        depth = 0;
            task_link* pump  = nullptr;
        };

        cpu_task_state states[arch::platform::max_cpu_count];

        void push_active(cpu_task_state& state, task_link* link, task_link* saved) {
            if (state.depth < max_resume_depth) {
                state.active[state.depth]     = link;
                state.saved_pump[state.depth] = saved;

                ++state.depth;
            }
        }

        void pop_active(cpu_task_state& state) {
            if (state.depth != 0)
                --state.depth;
        }
    } // namespace

    void task_resume_begin(task_link* link) {
        const u32 cpu = arch::cpu::current_index();

        if (cpu >= arch::platform::max_cpu_count)
            return;

        auto& state = states[cpu];

        push_active(state, link, state.pump);

        state.pump = nullptr;
    }

    void task_resume_end(task_link* link, bool done) {
        const u32 cpu = arch::cpu::current_index();

        if (cpu >= arch::platform::max_cpu_count)
            return;

        auto& state = states[cpu];

        if (state.depth == 0)
            return;

        task_link* const saved = state.saved_pump[state.depth - 1];

        pop_active(state);

        state.pump = done ? saved : link;
    }

    task_link* task_begin_resume(task_link* root) {
        const u32 cpu = arch::cpu::current_index();

        if (cpu >= arch::platform::max_cpu_count)
            return nullptr;

        auto& state = states[cpu];

        task_link* const saved_pump = state.pump;
        state.pump                  = nullptr;

        push_active(state, root, saved_pump);

        return saved_pump;
    }

    void task_end_resume(task_link* root, task_link* saved_pump) {
        (void) root;

        const u32 cpu = arch::cpu::current_index();

        if (cpu >= arch::platform::max_cpu_count)
            return;

        auto& state = states[cpu];

        pop_active(state);

        state.pump = saved_pump;
    }

    task_link* task_submit_root() {
        const u32 cpu = arch::cpu::current_index();

        if (cpu >= arch::platform::max_cpu_count)
            return nullptr;

        const auto& state = states[cpu];

        if (state.depth == 0)
            return nullptr;

        return state.active[state.depth - 1];
    }

    task_link* task_pump_root() {
        const u32 cpu = arch::cpu::current_index();

        if (cpu >= arch::platform::max_cpu_count)
            return nullptr;

        return states[cpu].pump;
    }
} // namespace astia::core::detail

namespace {
    astia::core::spinlock task_context_spinlock;
    bool ctx_if_saved[astia::arch::platform::max_cpu_count]{};
    astia::u8 ctx_lock_depth[astia::arch::platform::max_cpu_count]{};
}

extern "C" void astia_task_context_lock() {
    const astia::u32 cpu = astia::arch::cpu::current_index();

    if (cpu < astia::arch::platform::max_cpu_count) {
        if (ctx_lock_depth[cpu] == 0) {
            ctx_if_saved[cpu] = astia::arch::cpu::check_interrupts();

            if (ctx_if_saved[cpu])
                astia::arch::cpu::nointerrupts();
        }

        if (ctx_lock_depth[cpu] != 0xff)
            ++ctx_lock_depth[cpu];
    }

    task_context_spinlock.lock();
}

extern "C" void astia_task_context_unlock() {
    const astia::u32 cpu = astia::arch::cpu::current_index();

    task_context_spinlock.unlock();

    if (cpu < astia::arch::platform::max_cpu_count) {
        if (ctx_lock_depth[cpu] != 0)
            --ctx_lock_depth[cpu];

        if (ctx_lock_depth[cpu] == 0 && ctx_if_saved[cpu]) {
            ctx_if_saved[cpu] = false;

            astia::arch::cpu::interrupts();
        }
    }
}
