#include "scheduler.hpp"

#include <astia/arch/context.hpp>
#include <astia/arch/cpu.hpp>
#include <astia/io/service_context.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/timer.hpp>
#include <astia/core/rcu_runtime.hpp>
#include <astia/core/resume_queue.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/core/timer.hpp>
#include <astia/mm/share.hpp>
#include <astia/proc/thread.hpp>

#include "../ipc/futex.hpp"
#include "../sys/aio.hpp"
#include "proc.hpp"
#include "runnable_queue.hpp"
#include "wake_policy.hpp"

extern "C" void astia_epoll_expire_waiters(astia::u64 now_ticks) __attribute__((weak));

namespace astia::mod {
    // Provided when the module registry is linked into the kernel. Host tests
    // that link the scheduler without modules see a null hook.
    void service_module_waits() __attribute__((weak));
}

namespace astia::proc::scheduler {
    namespace {
        using queue_type = runnable_queue<thread, run_queue_capacity>;

        struct cpu_state {
            core::spinlock lock;
            queue_type     queue;
            thread*        idle_thread = nullptr;
            /// Monotonic high-water mark of the dispatched queue minimum.
            /// A woken thread's credit is bounded against it.
            u64 epoch = 0;

            enum class lifecycle : u8 { offline, online } status = lifecycle::offline;
        } cpus[max_cpu_count];

        /// Whether the timer interrupt that is pending interrupted user
        /// mode.  The trap records it; a port without the record keeps the
        /// kernel-time default.
        extern "C" bool astia_timer_tick_from_user() __attribute__((weak));

        /// Whether the port's timer trap only counts the tick and defers its
        /// callbacks to schedule points (astiakrn#1194).  Every other port
        /// runs the hook from the interrupt, so draining there as well would
        /// race the tick path and run its callbacks twice (astiakrn#1256).
        extern "C" bool astia_timer_tick_deferred() __attribute__((weak));

        /// Last tick count a deferred drain serviced, claimed with one
        /// exchange on the shared counter so exactly one schedule point runs
        /// a tick's callbacks.
        astia::atomic<u64> deferred_tick_serviced{0};

        bool initialized = false;

        queue_type::policy queue_policy(const thread* value) {
            return {.vruntime = value->vruntime(),
                    .priority = value->rt_priority(),
                    .realtime = value->sched_class() == scheduling_class::realtime};
        }

        void idle_entry(void*) {
            // Entered by a switch like any other thread, and the switcher's
            // gate is not ours to keep: open it so the next tick can take
            // the CPU back out of the halt below.
            arch::cpu::interrupts();

            while (true) {
                arch::cpu::halt();

                (void) arch::cpu::consume_reschedule();
                (void) arch::cpu::consume_should_yield();

                // Always pass through yield(): it drains deferred tick work
                // (a port may count the timer in the trap but only run its
                // callbacks from a schedule point, astiakrn#1194).
                yield();

            }
        }

        /// Queue of `value`'s CPU, or null when that CPU cannot accept it.
        cpu_state* queue_for(const thread* value) {
            const u32 index = value->cpu_owner();

            if (index >= max_cpu_count ||
                cpus[index].status != cpu_state::lifecycle::online)
                return nullptr;

            return &cpus[index];
        }

        bool runnable(thread* value) {
            return value->state() == thread_state::runnable &&
                   value->owner()->state() != process_state::stopped;
        }

        /// Raise the CPU's epoch to the dispatched minimum.  Caller holds
        /// the queue lock.  The epoch only grows, so one long run cannot be
        /// followed by a sleeper carrying credit from before it.
        void advance_epoch(cpu_state& state, u64 minimum) {
            if (minimum > state.epoch)
                state.epoch = minimum;
        }

        /// Admit `value` to its owner's run queue, deferring the wake when the
        /// queue is saturated.  Returns false only when the CPU cannot take it
        /// at all; the caller must then not leave the thread runnable.
        bool enqueue(thread* value) {
            if (value == nullptr)
                return false;

            for (u32 attempt = 0; attempt <= max_cpu_count; ++attempt) {
                const u32 index = value->cpu_owner();
                if (index >= max_cpu_count)
                    return false;

                auto& state = cpus[index];

                arch::interrupt_spinlock_guard guard(state.lock);

                // An offline migration retargets the owner while holding
                // both locks; re-read it here so a wake either lands on the
                // new CPU or reports that the old one is gone.
                if (value->cpu_owner() != index)
                    continue;

                if (state.status != cpu_state::lifecycle::online)
                    return false;

                // Wake admission is the only place the bound applies: a
                // thread that slept through a long run may carry unbounded
                // credit, but a preemption or handoff placement must keep
                // its earned position verbatim.
                if (value->sched_class() == scheduling_class::normal) {
                    const u64 bounded = queue_type::bounded_wake_vruntime(
                        value->vruntime(), state.epoch, wake_lag_bound);

                    if (bounded > value->vruntime())
                        value->charge_runtime(bounded - value->vruntime());
                }

                return state.queue.enqueue(value, queue_policy(value));
            }

            return false;
        }

        /// Queue `previous` for another turn and choose what runs next.
        queue_type::requeue_result requeue(thread* previous, bool voluntary) {
            auto* state = queue_for(previous);
            if (state == nullptr)
                return {};

            arch::interrupt_spinlock_guard guard(state->lock);

            u64 minimum = state->queue.minimum_vruntime();

            if (previous->sched_class() == scheduling_class::normal) {
                const u64 value = previous->vruntime();

                if (minimum == 0 || value < minimum)
                    minimum = value;
            }

            const auto result = state->queue.requeue(previous, queue_policy(previous),
                                                     voluntary, runnable, queue_policy);

            advance_epoch(*state, minimum);

            return result;
        }

        bool rebalance_idle_cpu(u32 target_index) {
            if (target_index >= max_cpu_count ||
                cpus[target_index].status != cpu_state::lifecycle::online)
                return false;

            for (u32 source_index = 0; source_index < max_cpu_count; ++source_index) {
                if (source_index == target_index ||
                    cpus[source_index].status != cpu_state::lifecycle::online)
                    continue;

                const u32 first =
                    source_index < target_index ? source_index : target_index;
                const u32 second =
                    source_index < target_index ? target_index : source_index;

                arch::interrupt_spinlock_guard first_guard(cpus[first].lock);
                arch::interrupt_spinlock_guard second_guard(cpus[second].lock);

                auto& source = cpus[source_index];
                auto& target = cpus[target_index];

                if (source.queue.size() <=
                        target.queue.size() + run_queue_rebalance_slack ||
                    target.queue.size() == run_queue_capacity)
                    continue;

                u32 position = queue_type::none;
                u64 earliest = ~u64{0};

                source.queue.for_each(
                    [&](u32 slot, thread* value, u64 sequence, bool active) {
                        if (!active || value->state() != thread_state::runnable ||
                            !value->migratable())
                            return;

                        if (position == queue_type::none || sequence < earliest) {
                            position = slot;
                            earliest = sequence;
                        }
                    });

                if (position == queue_type::none)
                    continue;

                thread* value = source.queue.value_at(position);

                source.queue.erase(position);

                if (!target.queue.insert(value, queue_policy(value))) {
                    (void) source.queue.insert(value, queue_policy(value));

                    continue;
                }

                value->cpu_owner(target_index);

                return true;
            }

            return false;
        }

        thread* select_next(u32 index) {
            auto& state = cpus[index];

            arch::interrupt_spinlock_guard guard(state.lock);

            const u64 minimum = state.queue.minimum_vruntime();

            thread* next = state.queue.pick(runnable, queue_policy);

            if (next != nullptr)
                advance_epoch(state, minimum);

            return next;
        }

        u64 nice_charge(i32 nice) {
            // Integer approximation of a weighted fair scheduler: nice
            // -20 advances slowly, nice 19 advances quickly.
            return nice < 0 ? nice_charge_scale / static_cast<u32>(1 - nice)
                            : nice_charge_scale * static_cast<u32>(1 + nice);
        }

        /// Restore the interrupt gate after the scheduler has finished its
        /// masked bookkeeping.  A thread parked on a timer frame stays
        /// masked — its iret restores RFLAGS.IF — while a thread that
        /// blocked in kernel code gets back exactly what it yielded with.
        void restore_gate(bool open) {
            if (open)
                arch::cpu::interrupts();
        }
    } // namespace

    bool init() {
        initialized = proc::current_thread() != nullptr;

        if (!initialized || !arch::register_timer_hook(tick))
            return false;

        // The RCU domain is 1.5 MiB.  Allocate it while the heap still has
        // room for a contiguous block: the first context switch would
        // otherwise allocate it lazily, and a teardown path after an exec can
        // no longer find one.
        (void) core::system_rcu_domain();

        if (!init_cpu(arch::cpu::current_index()))
            return false;

        return true;
    }

    bool init_cpu(u32 cpu_index) {
        if (!initialized || cpu_index >= max_cpu_count ||
            cpus[cpu_index].status == cpu_state::lifecycle::online)
            return false;

        auto& state = cpus[cpu_index];

        thread* idle = state.idle_thread;

        if (idle == nullptr) {
            auto value = mm::share<thread>(proc::kernel_process(), proc::allocate_tid());

            if (!value || !value->prepare_kernel(idle_entry, nullptr) ||
                !proc::kernel_process()->add_thread(value))
                return false;

            value->idle(true);

            idle = value.get();
        }

        // The idle thread is the scheduler's fallback rather than a queued
        // thread: it is runnable but never enqueued, so it is the one value
        // outside the "runnable implies queued or deferred" invariant.
        idle->state(thread_state::runnable);
        idle->cpu_owner(cpu_index);

        {
            arch::interrupt_spinlock_guard guard(state.lock);

            state.idle_thread = idle;
            state.status      = cpu_state::lifecycle::online;

            arch::cpu::note_online(cpu_index);
        }

        // APs enter directly in their idle loop rather than through a
        // context switch, so publish the CPU-local current object now.  The
        // BSP already owns its bootstrap thread and keeps it.
        if (proc::current_thread() == nullptr) {
            idle->state(thread_state::running);
            proc::set_current_thread(idle);
        }

        return true;
    }

    bool start_cpu(u32 cpu_index) {
        if (!initialized || cpu_index >= max_cpu_count ||
            cpus[cpu_index].status != cpu_state::lifecycle::online ||
            proc::current_thread() != nullptr)
            return false;

        auto* idle = cpus[cpu_index].idle_thread;
        if (idle == nullptr)
            return false;

        // This saved context is one-shot: the AP never returns to its
        // bootstrap stack once the idle thread starts.
        auto* bootstrap = arch::context_create();
        if (bootstrap == nullptr)
            return false;

        idle->state(thread_state::running);
        proc::set_current_thread(idle);

        if (idle->kernel_stack_top() != 0)
            arch::cpu::set_kernel_stack(idle->kernel_stack_top());

        // Initialise the deferred AIO state and user-memory adapter here in
        // thread context before switching stacks.  The timer tick also touches
        // them, and a first lazy allocation there would have to grow the heap
        // from interrupt context.
        sys::io_process_deferred_ready();

        // An AP arrives here on its bootstrap stack; entering the idle thread
        // through context_switch installs its prepared kernel stack before
        // yield() can run deferred work on this CPU.  Calling yield() directly
        // sees next == previous and returns without switching stacks, leaving
        // the AP idle path (and TSS/syscall stack top) on the small bootstrap
        // stack.
        arch::context_switch(bootstrap, idle->context());

        return true;
    }

    bool offline_cpu(u32 cpu_index) {
        if (!initialized || cpu_index >= max_cpu_count)
            return false;

        const u32 self = arch::cpu::current_index();

        if (cpu_index == self || self >= max_cpu_count)
            return false;

        auto& source = cpus[cpu_index];
        auto& target = cpus[self];

        const u32 first  = cpu_index < self ? cpu_index : self;
        const u32 second = cpu_index < self ? self : cpu_index;

        {
            arch::interrupt_guard          gate;
            arch::interrupt_spinlock_guard first_guard(cpus[first].lock);
            arch::interrupt_spinlock_guard second_guard(cpus[second].lock);

            if (source.status != cpu_state::lifecycle::online ||
                target.status != cpu_state::lifecycle::online)
                return false;

            const thread* current = proc::current_thread_on(cpu_index);

            if (current != nullptr && current != source.idle_thread)
                return false;

            (void) source.queue.move_all_to(
                target.queue, queue_policy,
                [self](thread* value) { value->cpu_owner(self); });

            source.status = cpu_state::lifecycle::offline;

            // Publish the removal under the CPU locks and before the CPU is
            // left parked: a remote sender either addresses it while it is
            // still interrupt-receptive, or observes the cleared bit and
            // skips it.  A future hot-unplug must gate interrupts only after
            // this returns.
            arch::cpu::note_offline(cpu_index);
        }

        arch::cpu::request_reschedule();

        return true;
    }

    namespace {
        mm::shptr<thread> create_kernel_impl(u32 cpu_index, kernel_entry entry,
                                             void* argument, scheduling_class sched_class,
                                             i32 nice, u8 rt_priority,
                                             thread_options options) {
            if (!initialized || entry == nullptr || proc::kernel_process() == nullptr)
                return {};

            if (cpu_index >= max_cpu_count ||
                cpus[cpu_index].status != cpu_state::lifecycle::online)
                return {};

            auto value = mm::share<thread>(proc::kernel_process(), proc::allocate_tid());

            if (!value || !value->prepare_kernel(entry, argument) ||
                !proc::kernel_process()->add_thread(value))
                return {};

            value->sched_class(sched_class);
            value->nice(nice);
            value->rt_priority(rt_priority);
            value->state(thread_state::runnable);
            value->cpu_owner(cpu_index);
            value->migratable(options == thread_options::migratable);

            arch::interrupt_guard gate;

            if (!enqueue(value.get())) {
                proc::kernel_process()->release_thread(value.get());

                return {};
            }

            if (cpu_index != arch::cpu::current_index())
                arch::cpu::request_reschedule();

            return value;
        }
    }

    mm::shptr<thread> create_kernel(kernel_entry entry, void* argument,
                                    scheduling_class sched_class, i32 nice,
                                    u8 rt_priority, thread_options options) {
        return create_kernel_impl(arch::cpu::current_index(), entry, argument,
                                  sched_class, nice, rt_priority, options);
    }

    mm::shptr<thread> create_kernel_on(u32 cpu_index, kernel_entry entry, void* argument,
                                       scheduling_class sched_class, i32 nice,
                                       u8 rt_priority, thread_options options) {
        return create_kernel_impl(cpu_index, entry, argument, sched_class, nice,
                                  rt_priority, options);
    }

    bool spawn_kernel(kernel_entry entry, void* argument, scheduling_class sched_class,
                      i32 nice, u8 rt_priority, thread_options options) {
        auto value =
            create_kernel(entry, argument, sched_class, nice, rt_priority, options);

        if (!value || value->detach() != 0)
            return false;

        return true;
    }

    bool migrate(thread* value, u32 cpu_index) {
        if (!initialized || value == nullptr || cpu_index >= max_cpu_count ||
            cpus[cpu_index].status != cpu_state::lifecycle::online ||
            value->cpu_owner() == cpu_index || !value->queued() ||
            value->state() != thread_state::runnable)
            return false;

        const u32 source_index = value->cpu_owner();

        if (source_index >= max_cpu_count ||
            cpus[source_index].status != cpu_state::lifecycle::online)
            return false;

        arch::interrupt_guard gate;

        auto& source = cpus[source_index];
        auto& target = cpus[cpu_index];

        const u32 first_index  = source_index < cpu_index ? source_index : cpu_index;
        const u32 second_index = source_index < cpu_index ? cpu_index : source_index;

        arch::interrupt_spinlock_guard first_guard(cpus[first_index].lock);
        arch::interrupt_spinlock_guard second_guard(cpus[second_index].lock);

        if (source.status != cpu_state::lifecycle::online ||
            target.status != cpu_state::lifecycle::online ||
            value->cpu_owner() != source_index)
            return false;

        const u32 slot = value->run_slot();

        if (source.queue.value_at(slot) != value)
            return false;

        if (target.queue.size() == run_queue_capacity)
            return false;

        source.queue.erase(slot);

        if (!target.queue.insert(value, queue_policy(value))) {
            (void) source.queue.insert(value, queue_policy(value));

            return false;
        }

        value->cpu_owner(cpu_index);

        arch::cpu::request_reschedule();

        return true;
    }

    bool wake(thread* value) {
        arch::interrupt_guard gate;

        if (!wake_thread(value, enqueue))
            return false;

        arch::cpu::request_reschedule();

        return true;
    }

    bool runnable_ready() {
        if (!initialized)
            return false;

        const u32 index = arch::cpu::current_index();

        if (index >= max_cpu_count || cpus[index].status != cpu_state::lifecycle::online)
            return false;

        auto& state = cpus[index];

        arch::interrupt_spinlock_guard guard(state.lock);

        return state.queue.any([](thread* value) {
            return value->state() == thread_state::runnable &&
                   value->owner()->state() != process_state::stopped;
        });
    }

    void tick(bool from_user) {
        core::run_timers(arch::timer_ns());

        sys::io_poll_tick();
        futex_tick();
        proc::expire_signal_waiters();

        if (astia_epoll_expire_waiters != nullptr)
            astia_epoll_expire_waiters(arch::timer_ticks());

        proc::expire_alarms();

        thread* current = proc::current_thread();
        if (current != nullptr) {
            if (current->sched_class() == scheduling_class::normal)
                current->charge_runtime(nice_charge(current->nice()));

            current->charge_cpu_tick(from_user);
        }

        // The timer handler must not switch stacks from inside IRQ dispatch.
        // The ISR epilogue consumes this request after dispatch has returned.
        arch::cpu::request_local_reschedule();
    }

    void yield() {
        if (!initialized)
            return;

        // Drain a deferred timer interrupt: some ports (SPARC64) count the
        // tick in the trap but must not run callbacks from IRQ context, so
        // the scheduler services it here, where resuming is legal
        // (astiakrn#1194).  A port whose interrupt already runs the hook
        // must not drain again (astiakrn#1256).
        if (astia_timer_tick_deferred != nullptr && astia_timer_tick_deferred()) {
            // The hook runs as it would from an interrupt: masked, so a tick
            // cannot nest inside it (a TL=2 timer trap has no handler).
            arch::interrupt_guard gate;

            const u64 now = arch::timer_ticks();

            if (deferred_tick_serviced.exchange(now, astia::memory_order::acq_rel) != now)
                tick(astia_timer_tick_from_user != nullptr ? astia_timer_tick_from_user()
                                                           : false);
        }

        thread* previous = proc::current_thread();

        const u32 cpu_index = arch::cpu::current_index();

        if (previous == nullptr)
            return;

        // The readiness-service nesting belongs to this thread's execution
        // context.  Park it on the thread for the duration of the scheduler
        // pass (which runs deferred completions with a fresh context) and
        // restore the incoming thread's depth before switching stacks.
        const u8 previous_service_depth = io::scheduler_service_depth[cpu_index];

        previous->io_service_depth(previous_service_depth);

        io::scheduler_service_depth[cpu_index] = 0;

        arch::interrupt_guard gate;

        const bool gate_open = gate.was_open();

        // Charge every requeue, not only gate-open ones: a thread that yields
        // involuntarily (IRQ) with an uncharged vruntime would otherwise be
        // picked straight back and monopolise the queue.
        if (previous->sched_class() == scheduling_class::normal)
            previous->charge_runtime(nice_charge(previous->nice()));

        sys::io_process_deferred_ready();

        if (astia::mod::service_module_waits != nullptr)
            astia::mod::service_module_waits();

        (void) core::drain_resumes();

        thread* next = nullptr;

        if (!previous->idle() && (previous->state() == thread_state::running ||
                                  previous->state() == thread_state::runnable)) {
            previous->state(thread_state::runnable);

            const auto requeued = requeue(previous, gate_open);

            if (!requeued.queued) {
                previous->state(thread_state::running);
                previous->clear_parked();

                io::scheduler_service_depth[cpu_index] = previous_service_depth;

                return;
            }

            next = requeued.next;
        }

        if (next == nullptr)
            next = select_next(cpu_index);

        if (next == nullptr && previous->idle() && rebalance_idle_cpu(cpu_index))
            next = select_next(cpu_index);

        if (next == nullptr)
            next = cpus[cpu_index].idle_thread;

        if (next == nullptr) {
            if (previous->state() != thread_state::dead) {
                previous->state(thread_state::running);
                previous->clear_parked();
            }

            return;
        }

        if (next == previous) {
            previous->state(thread_state::running);
            previous->clear_parked();

            return;
        }

        next->state(thread_state::running);
        next->clear_parked();
        proc::set_current_thread(next);

        if (next->owner()->address_space() != nullptr)
            next->owner()->address_space()->activate();
        else if (mm::address_space::kernel().valid())
            mm::address_space::kernel().activate();

        if (next->kernel_stack_top() != 0)
            arch::cpu::set_kernel_stack(next->kernel_stack_top());

        io::scheduler_service_depth[cpu_index] = next->io_service_depth();

        previous->task_context(astia_task_context_get());
        (void) astia_task_context_set(next->task_context());

        previous->gate_open(gate_open);
        gate.release_masked();
        arch::context_switch(previous->context(), next->context());

        if (auto* current = proc::current_thread(); current != nullptr)
            current->sample_kernel_stack();

        core::system_rcu_quiescent(cpu_index);
        (void) core::system_rcu_poll();

        if (astia::mod::service_module_waits != nullptr)
            astia::mod::service_module_waits();

        (void) core::drain_resumes();
        // We are now running as `next`, still masked.  `previous` (and any
        // thread that deferred its own destruction in finish()) can no
        // longer run on its kernel stack, so dead threads queued by
        // finish() can be destroyed safely here — with the gate still
        // shut, because the heap this frees into is shared with this very
        // path.
        proc::reap_dead_threads();
        proc::reap_dead_processes();
        // reap_dead_threads() may have dropped the last reference to
        // `previous` (freeing it and its kernel stack): use the gate value
        // cached before the switch, never re-read the object.
        restore_gate(gate_open);
    }

    bool ready() {
        return initialized;
    }

    extern "C" void astia_reschedule_if_needed() {
        if (!initialized ||
            (!arch::cpu::consume_should_yield() && !arch::cpu::consume_reschedule()))
            return;

        yield();
    }
} // namespace astia::proc::scheduler

namespace astia::proc {
    bool spawn_thread(void (*entry)(void*), void* argument) {
        return entry != nullptr && scheduler::spawn_kernel(entry, argument);
    }

    void yield() {
        scheduler::yield();
    }
} // namespace astia::proc
