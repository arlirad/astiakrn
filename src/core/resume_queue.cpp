#include <astia/arch/cpu.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/atomic.hpp>
#include <astia/core/resume_queue.hpp>
#include <astia/resource_limits.hpp>

#include <new>

namespace astia::core {
    namespace {
        constexpr u32 max_cpus       = arch::platform::max_cpu_count;
        constexpr u32 queue_capacity = resource_limits::queue::resume;
        constexpr u16 slot_capacity  = queue_capacity * 2;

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
            resume_slot                     slots[slot_capacity]{};
            std::coroutine_handle<>         active{};
            u32                             redirect  = 0;
            u32                             used      = 0;
            bool                            accepting = true;
        };

        // Allocated for the CPUs the machine actually has: a static
        // max_cpus array is 11 MiB of BSS on x86_64 for 256 CPUs that a
        // typical machine never has.
        cpu_queue* queues             = nullptr;
        u32        queue_count        = 0;
        bool       queues_initialized = false;

        // Serialises queue-to-queue moves against cancel_resume()'s scan: a
        // cancelled entry must not hop past the scan cursor and resume after
        // its awaiter has been destroyed.  Lock order: migration_lock, then
        // the two queue locks in ascending CPU-index order.
        spinlock migration_lock;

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

        bool holds_entry(cpu_queue& queue, std::coroutine_handle<> continuation,
                         u64 generation) {
            for (u16 i = 0; i < slot_capacity; ++i) {
                resume_slot& slot = queue.slots[i];

                const auto state = static_cast<slot_state>(
                    astia::atomic_ref<u8>(slot.state).load(astia::memory_order::acquire));

                if ((state == slot_state::queued || state == slot_state::running) &&
                    slot.continuation.address() == continuation.address() &&
                    slot.generation == generation)
                    return true;
            }

            return false;
        }

        bool running_entry(cpu_queue& queue, std::coroutine_handle<> continuation,
                           u64 generation) {
            for (u16 i = 0; i < slot_capacity; ++i) {
                resume_slot& slot = queue.slots[i];

                if (slot.continuation.address() == continuation.address() &&
                    (generation == 0 || slot.generation == generation) &&
                    is_state(slot, slot_state::running))
                    return true;
            }

            return false;
        }

        /// Append `continuation` at the tail of `queue`, deduplicating on
        /// (continuation, generation).  Caller holds queue.lock.
        bool enqueue_locked(cpu_queue& queue, std::coroutine_handle<> continuation,
                            u64 generation) {
            if (holds_entry(queue, continuation, generation))
                return true;

            u16  free  = 0;
            bool found = false;

            for (u16 i = 0; i < slot_capacity; ++i) {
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
                if (queue.overflow.try_push(free))
                    return true;

                release_slot(queue, slot);

                return false;
            }

            if (queue.ready.try_push(free) || queue.overflow.try_push(free))
                return true;

            release_slot(queue, slot);

            return false;
        }

        /// How many appends `queue` can still take without reordering its
        /// tail.  Caller holds queue.lock.
        usz append_room(cpu_queue& queue) {
            const usz overflow = queue.overflow.size_approx();
            if (overflow != 0)
                return queue_capacity - overflow;

            return slot_capacity - queue.ready.size_approx();
        }

        /// Follow redirects until a queue that accepts new entries is found.
        /// Caller holds migration_lock, so no other move can close it.
        bool resolve_accepting(u32& target) {
            for (u32 hop = 0; hop < queue_count; ++hop) {
                if (target >= queue_count)
                    return false;

                bool accepting = false;
                u32  next      = target;

                {
                    arch::interrupt_spinlock_guard guard(queues[target].lock);

                    accepting = queues[target].accepting;
                    next      = queues[target].redirect;
                }

                if (accepting)
                    return true;

                target = next;
            }

            return false;
        }

        /// Move every parked entry from `source_index` to `target_index` in
        /// drain order.  Caller holds migration_lock.  A running entry is not
        /// in either index queue: the CPU resuming it releases it, and a
        /// parked CPU cannot be running one.
        bool move_all_from(u32 source_index, u32 target_index) {
            const u32 first  = source_index < target_index ? source_index : target_index;
            const u32 second = source_index < target_index ? target_index : source_index;

            arch::interrupt_spinlock_guard first_guard(queues[first].lock);
            arch::interrupt_spinlock_guard second_guard(queues[second].lock);

            cpu_queue& source = queues[source_index];
            cpu_queue& target = queues[target_index];

            usz parked = 0;

            for (u16 i = 0; i < slot_capacity; ++i) {
                if (is_state(source.slots[i], slot_state::queued))
                    ++parked;
            }

            if (parked > append_room(target))
                return false;

            u16 index = 0;

            while (take_slot(source, index)) {
                resume_slot& slot = source.slots[index];

                if (is_state(slot, slot_state::canceled)) {
                    release_slot(source, slot);

                    continue;
                }

                const bool appended =
                    enqueue_locked(target, slot.continuation, slot.generation);

                release_slot(source, slot);

                if (!appended) {
                    // Unreachable: append_room() reserved the tail under the
                    // target lock.  Leave the source accepting so the rest of
                    // its entries keep a drain point.
                    return false;
                }
            }

            source.redirect  = target_index;
            source.accepting = false;

            return true;
        }
    } // namespace

    const char* init_error_text(init_error error) {
        switch (error) {
        case init_error::none:
            return "ok";
        case init_error::allocation_failed:
            return "allocation failed";
        }

        return "unknown";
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

            queues[i].redirect  = i;
            queues[i].accepting = true;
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

        const u32 self = arch::cpu::current_index();
        u32       cpu  = self;

        for (u32 hop = 0; hop < queue_count; ++hop) {
            if (cpu >= queue_count)
                return false;

            cpu_queue& queue = queues[cpu];

            bool enqueued = false;
            u32  next     = cpu;

            {
                arch::interrupt_spinlock_guard guard(queue.lock);

                if (queue.accepting) {
                    if (!enqueue_locked(queue, continuation, generation))
                        return false;

                    enqueued = true;
                }
                else {
                    next = queue.redirect;
                }
            }

            if (!enqueued) {
                cpu = next;

                continue;
            }

            if (cpu == self)
                arch::cpu::request_local_reschedule();
            else
                arch::cpu::request_reschedule();

            return true;
        }

        return false;
    }

    void cancel_resume(std::coroutine_handle<> continuation, u64 generation) {
        if (!continuation)
            return;

        const u32 self_index = arch::cpu::current_index();

        cpu_queue* self = self_index < queue_count ? &queues[self_index] : nullptr;

        while (true) {
            bool waiting = false;

            {
                arch::interrupt_spinlock_guard migrate_guard(migration_lock);

                for (u32 cpu = 0; cpu < queue_count; ++cpu) {
                    cpu_queue& queue = queues[cpu];

                    arch::interrupt_spinlock_guard guard(queue.lock);

                    if (queue.used == 0)
                        continue;

                    for (u16 i = 0; i < slot_capacity; ++i) {
                        resume_slot& slot = queue.slots[i];

                        if (slot.continuation.address() != continuation.address())
                            continue;

                        if (generation != 0 && slot.generation != generation)
                            continue;

                        const auto state = static_cast<slot_state>(
                            astia::atomic_ref<u8>(slot.state)
                                .load(astia::memory_order::acquire));

                        if (state == slot_state::queued) {
                            astia::atomic_ref<u8>(slot.state)
                                .store(static_cast<u8>(slot_state::canceled),
                                       astia::memory_order::release);
                        }
                        else if (state == slot_state::running) {
                            if (&queue == self &&
                                queue.active.address() == continuation.address())
                                continue;

                            waiting = true;
                        }
                    }
                }
            }

            if (!waiting)
                return;

            while (true) {
                bool running = false;

                {
                    arch::interrupt_spinlock_guard migrate_guard(migration_lock);

                    for (u32 cpu = 0; cpu < queue_count && !running; ++cpu) {
                        arch::interrupt_spinlock_guard guard(queues[cpu].lock);

                        running = queues[cpu].used != 0 &&
                                  running_entry(queues[cpu], continuation, generation);
                    }
                }

                if (!running)
                    break;

                arch::cpu::relax();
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

            slot.continuation.resume();

            {
                arch::interrupt_spinlock_guard guard(queue.lock);

                queue.active = {};

                release_slot(queue, slot);
            }

            ++count;
        }

        return count;
    }

    bool resume_queue_offline(u32 cpu_index, u32 target_index) {
        // Nothing can have been parked before initialization, so there is
        // nothing to strand.
        if (!astia::atomic_ref<bool>(queues_initialized)
                 .load(astia::memory_order::acquire))
            return true;

        if (cpu_index >= queue_count || target_index >= queue_count ||
            cpu_index == target_index)
            return false;

        arch::interrupt_spinlock_guard migrate_guard(migration_lock);

        u32 target = target_index;

        if (!resolve_accepting(target))
            return false;

        if (target == cpu_index)
            return false;

        return move_all_from(cpu_index, target);
    }

    void resume_queue_online(u32 cpu_index) {
        if (!astia::atomic_ref<bool>(queues_initialized)
                 .load(astia::memory_order::acquire))
            return;

        if (cpu_index >= queue_count)
            return;

        arch::interrupt_spinlock_guard guard(queues[cpu_index].lock);

        queues[cpu_index].accepting = true;
        queues[cpu_index].redirect  = cpu_index;
    }
} // namespace astia::core
