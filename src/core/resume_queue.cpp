#include <astia/arch/cpu.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/atomic.hpp>
#include <astia/core/resume_queue.hpp>
#include <astia/core/task.hpp>
#include <astia/resource_limits.hpp>

#include <new>

namespace astia::core {
    namespace {
        constexpr u32 max_cpus       = arch::platform::max_cpu_count;
        constexpr u32 queue_capacity = resource_limits::queue::resume;

        enum class slot_state : u8 {
            free,
            queued,
            running,
            canceled,
        };

        struct resume_slot {
            std::coroutine_handle<> continuation{};
            u64                     generation = 0;
            u8                      state      = static_cast<u8>(slot_state::free);
        };

        struct cpu_queue {
            spinlock                        lock;
            mpmc_queue<u16, queue_capacity> ready;
            mpmc_queue<u16, queue_capacity> overflow;
            resume_slot                     slots[queue_capacity * 2]{};
            std::coroutine_handle<>         active{};
            u32                             used = 0;
        };

        // Allocated for the CPUs the machine actually has: a static
        // max_cpus array is 11 MiB of BSS on x86_64 for 256 CPUs that a
        // typical machine never has.
        cpu_queue* queues             = nullptr;
        u32        queue_count        = 0;
        bool       queues_initialized = false;

        astia::atomic<u64> next_generation_counter{1};

        bool is_state(resume_slot& slot, slot_state expected) {
            return astia::atomic_ref<u8>(slot.state).load(astia::memory_order::acquire) ==
                   static_cast<u8>(expected);
        }

        void release_slot(cpu_queue& queue, resume_slot& slot) {
            if (is_state(slot, slot_state::free))
                return;

            slot.continuation = {};
            slot.generation   = 0;

            astia::atomic_ref<u8>(slot.state)
                .store(static_cast<u8>(slot_state::free), astia::memory_order::release);

            if (queue.used != 0)
                --queue.used;
        }

        bool take_slot(cpu_queue& queue, u16& index) {
            if (queue.ready.try_pop(index))
                return true;

            return queue.overflow.try_pop(index);
        }

        void discard_canceled(cpu_queue& queue, u16 index) {
            resume_slot& slot = queue.slots[index];

            if (is_state(slot, slot_state::canceled))
                release_slot(queue, slot);
        }
    }

    const char* init_error_text(init_error error) {
        switch (error) {
        case init_error::none:
            return "ok";
        case init_error::allocation_failed:
            return "allocation failed";
        }

        return "unknown";
    }

    u64 next_resume_generation() {
        return next_generation_counter.fetch_add(1, astia::memory_order::relaxed);
    }

    init_error initialize_resume_queues() {
        if (astia::atomic_ref<bool>(queues_initialized)
                .load(astia::memory_order::acquire))
            return init_error::none;

        u32 online = arch::platform::online_cpu_count();
        if (online == 0)
            online = 1;

        if (online > max_cpus)
            online = max_cpus;

        queues = new (std::nothrow) cpu_queue[online];
        if (queues == nullptr)
            return init_error::allocation_failed;

        queue_count = online;

        for (u32 i = 0; i < queue_count; ++i) {
            queues[i].ready.initialize();
            queues[i].overflow.initialize();
        }

        astia::atomic_ref<bool>(queues_initialized)
            .store(true, astia::memory_order::release);

        return init_error::none;
    }

#ifdef ASTIA_HOST_TEST
    namespace detail {
        void reset_resume_queues_for_test() {
            delete[] queues;

            queues      = nullptr;
            queue_count = 0;

            astia::atomic_ref<bool>(queues_initialized)
                .store(false, astia::memory_order::release);
        }
    } // namespace detail
#endif

    bool schedule_resume(std::coroutine_handle<> continuation, u64 generation) {
        if (!continuation)
            return false;

        if (!astia::atomic_ref<bool>(queues_initialized)
                 .load(astia::memory_order::acquire))
            return false;

        const u32 cpu = arch::cpu::current_index();
        if (cpu >= queue_count)
            return false;

        cpu_queue& queue = queues[cpu];

        arch::interrupt_spinlock_guard guard(queue.lock);

        // Dedup only against queued slots.  A running slot's continuation can
        // re-park on a new completion, and a fresh completion restarts its
        // generation at 1: matching the running slot would silently drop the
        // wake for the new park (astiakrn#1300).  A duplicate schedule for
        // the same park cannot slip through either way - one completion
        // completes at most once (begin_completion is a CAS from pending).
        for (u16 i = 0; i < queue_capacity * 2; ++i) {
            resume_slot& slot = queue.slots[i];

            const auto state = static_cast<slot_state>(
                astia::atomic_ref<u8>(slot.state).load(astia::memory_order::acquire));

            if (state == slot_state::queued &&
                slot.continuation.address() == continuation.address() &&
                slot.generation == generation)
                return true;
        }

        u16  free  = 0;
        bool found = false;

        for (u16 i = 0; i < queue_capacity * 2; ++i) {
            if (is_state(queue.slots[i], slot_state::free)) {
                free  = i;
                found = true;

                break;
            }
        }

        if (!found)
            return false;

        resume_slot& slot = queue.slots[free];

        slot.continuation = continuation;
        slot.generation   = generation;

        ++queue.used;
        astia::atomic_ref<u8>(slot.state)
            .store(static_cast<u8>(slot_state::queued), astia::memory_order::release);

        if (!queue.overflow.empty_approx()) {
            if (queue.overflow.try_push(free)) {
                arch::cpu::request_local_reschedule();

                return true;
            }

            release_slot(queue, slot);

            return false;
        }

        if (queue.ready.try_push(free) || queue.overflow.try_push(free)) {
            arch::cpu::request_local_reschedule();

            return true;
        }

        release_slot(queue, slot);

        return false;
    }

    void cancel_resume(std::coroutine_handle<> continuation, u64 generation) {
        if (!continuation)
            return;

        // Only online CPUs can own a queued handle; the queue array is
        // sized for exactly those CPUs.
        for (u32 cpu = 0; cpu < queue_count; ++cpu) {
            cpu_queue& queue = queues[cpu];

            while (true) {
                arch::interrupt_spinlock_guard guard(queue.lock);

                if (queue.used == 0) {
                    guard.unlock();
                    break;
                }

                bool retry = false;

                for (u16 i = 0; i < queue_capacity * 2; ++i) {
                    resume_slot& slot = queue.slots[i];

                    const auto state =
                        static_cast<slot_state>(astia::atomic_ref<u8>(slot.state)
                                                    .load(astia::memory_order::acquire));

                    if (slot.continuation.address() != continuation.address())
                        continue;

                    if (generation != 0 && slot.generation != generation)
                        continue;

                    if (state == slot_state::queued) {
                        astia::atomic_ref<u8>(slot.state)
                            .store(static_cast<u8>(slot_state::canceled),
                                   astia::memory_order::release);
                    }
                    else if (state == slot_state::running) {
                        if (cpu == arch::cpu::current_index() &&
                            queue.active.address() == continuation.address())
                            continue;

                        retry = true;
                    }
                }

                guard.unlock();

                if (!retry)
                    break;

                while (true) {
                    bool running = false;

                    {
                        arch::interrupt_spinlock_guard wait_guard(queue.lock);

                        for (u16 i = 0; i < queue_capacity * 2; ++i) {
                            resume_slot& slot = queue.slots[i];

                            if (slot.continuation.address() == continuation.address() &&
                                (generation == 0 || slot.generation == generation) &&
                                is_state(slot, slot_state::running)) {
                                running = true;

                                break;
                            }
                        }
                    }

                    if (!running)
                        break;

                    arch::cpu::relax();
                }
            }
        }
    }

    u32 drain_resumes(u32 budget) {
        if (!astia::atomic_ref<bool>(queues_initialized)
                 .load(astia::memory_order::acquire))
            return 0;

        const u32 cpu = arch::cpu::current_index();
        if (cpu >= queue_count)
            return 0;

        cpu_queue& queue = queues[cpu];

        u32 count = 0;

        while (count < budget) {
            u16 index = 0;

            {
                arch::interrupt_spinlock_guard guard(queue.lock);

                if (!take_slot(queue, index))
                    break;

                resume_slot& slot = queue.slots[index];

                if (is_state(slot, slot_state::canceled)) {
                    discard_canceled(queue, index);
                    continue;
                }

                astia::atomic_ref<u8>(slot.state)
                    .store(static_cast<u8>(slot_state::running),
                           astia::memory_order::release);

                queue.active = slot.continuation;
            }

            resume_slot& slot = queue.slots[index];

            core::detail::resume_coroutine_root(slot.continuation);

            {
                arch::interrupt_spinlock_guard guard(queue.lock);

                queue.active = {};

                release_slot(queue, slot);
            }

            ++count;
        }

        return count;
    }
} // namespace astia::core
