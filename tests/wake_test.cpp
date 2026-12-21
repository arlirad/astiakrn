// The runnable/queued invariant under a saturated run queue.  These drive the
// shipping wake state machine and admission policy with a fake thread, so the
// scheduler's arch, process, and timer dependencies never enter the test.

#include "runnable_queue.hpp"
#include "support/test.hpp"
#include "wake_policy.hpp"

namespace {
    using namespace astia;
    using proc::runnable_queue;
    using proc::thread_state;

    struct fake_thread {
        thread_state state_value  = thread_state::blocked;
        bool         queued_value = false;
        u32          slot_value   = ~u32{0};
        bool         pending      = false;
        fake_thread* next         = nullptr;
        u64          vruntime     = 0;
        u8           priority     = 0;
        bool         realtime     = false;
        u32          run_count    = 0;

        thread_state state() const {
            return state_value;
        }

        void state(thread_state value) {
            state_value = value;
        }

        bool queued() const {
            return queued_value;
        }

        void queued(bool value) {
            queued_value = value;
        }

        u32 run_slot() const {
            return slot_value;
        }

        void run_slot(u32 value) {
            slot_value = value;
        }

        bool wake_pending() const {
            return pending;
        }

        void wake_pending(bool value) {
            pending = value;
        }

        fake_thread* wake_next() const {
            return next;
        }

        void wake_next(fake_thread* value) {
            next = value;
        }

        bool has_pending_resume() const {
            return pending;
        }

        bool parked() const {
            return false;
        }
    };

    using queue_type = runnable_queue<fake_thread, 4>;

    queue_type::policy policy_of(const fake_thread* value) {
        return {.vruntime = value->vruntime,
                .priority = value->priority,
                .realtime = value->realtime};
    }

    bool eligible(fake_thread* value) {
        return value->state() == thread_state::runnable;
    }

    struct fixture {
        queue_type queue;

        bool wake(fake_thread* value) {
            return proc::wake_thread(value, [this](fake_thread* target) {
                return queue.enqueue(target, policy_of(target));
            });
        }

        /// Run the next thread to completion (it leaves the run queue dead).
        bool dispatch() {
            fake_thread* value = queue.pick(eligible, policy_of);
            if (value == nullptr)
                return false;

            value->state(thread_state::dead);
            ++value->run_count;

            return true;
        }

        void fill(fake_thread* values, u32 count) {
            for (u32 i = 0; i < count; ++i) {
                values[i].state(thread_state::runnable);

                values[i].vruntime = i;

                ASTIA_CHECK(queue.enqueue(&values[i], policy_of(&values[i])));
            }
        }
    };
} // namespace

ASTIA_TEST(wake_blocked_thread_queues_it) {
    fixture     cpu;
    fake_thread value;

    value.state(thread_state::blocked);

    ASTIA_CHECK(cpu.wake(&value));
    ASTIA_CHECK(value.state() == thread_state::runnable);
    ASTIA_CHECK(value.queued());
    ASTIA_CHECK(value.run_slot() != queue_type::none);
    ASTIA_CHECK(!value.wake_pending());
    ASTIA_CHECK(cpu.queue.size() == 1);
    ASTIA_CHECK(cpu.queue.deferred_wake_count() == 0);

    ASTIA_CHECK(cpu.queue.pick(eligible, policy_of) == &value);
    ASTIA_CHECK(!value.queued());
}

ASTIA_TEST(wake_thread_in_each_blocking_state) {
    for (const thread_state initial :
         {thread_state::blocked, thread_state::sleeping, thread_state::fresh}) {
        fixture     cpu;
        fake_thread value;

        value.state(initial);

        ASTIA_CHECK(cpu.wake(&value));
        ASTIA_CHECK(value.state() == thread_state::runnable);
        ASTIA_CHECK(value.queued());
    }
}

ASTIA_TEST(wake_running_thread_is_accepted_without_a_second_queue_entry) {
    fixture     cpu;
    fake_thread value;

    value.state(thread_state::running);

    ASTIA_CHECK(cpu.wake(&value));
    ASTIA_CHECK(value.state() == thread_state::running);
    ASTIA_CHECK(!value.queued());
    ASTIA_CHECK(cpu.queue.size() == 0);
}

ASTIA_TEST(voluntary_requeue_of_only_thread_keeps_it_queued) {
    fixture     cpu;
    fake_thread value;

    value.state(thread_state::runnable);
    ASTIA_CHECK(cpu.queue.enqueue(&value, policy_of(&value)));
    ASTIA_CHECK(cpu.queue.pick(eligible, policy_of) == &value);

    value.state(thread_state::runnable);

    const auto result =
        cpu.queue.requeue(&value, policy_of(&value), true, eligible, policy_of);

    ASTIA_CHECK(!result.queued);
    ASTIA_CHECK(result.next == &value);
    ASTIA_CHECK(!value.queued());
    ASTIA_CHECK(cpu.queue.size() == 0);
}

ASTIA_TEST(wake_dead_thread_is_rejected_and_stays_dead) {
    fixture     cpu;
    fake_thread value;

    value.state(thread_state::dead);

    ASTIA_CHECK(!cpu.wake(&value));
    ASTIA_CHECK(value.state() == thread_state::dead);
    ASTIA_CHECK(!value.queued());
}

ASTIA_TEST(wake_reports_failure_and_restores_state_when_no_admission_exists) {
    fixture     cpu;
    fake_thread value;

    value.state(thread_state::blocked);

    // A pinned thread whose CPU is offline cannot be admitted anywhere.  The
    // wake must not leave it runnable with no run slot.
    ASTIA_CHECK(!proc::wake_thread(&value, [](fake_thread*) { return false; }));
    ASTIA_CHECK(value.state() == thread_state::blocked);
    ASTIA_CHECK(!value.queued());
    ASTIA_CHECK(!value.wake_pending());
}

ASTIA_TEST(wake_saturated_queue_defers_and_the_thread_eventually_runs) {
    fixture     cpu;
    fake_thread queued[4];
    fake_thread extra;

    cpu.fill(queued, 4);
    ASTIA_CHECK(cpu.queue.size() == queue_type::capacity);

    extra.state(thread_state::blocked);

    ASTIA_CHECK(cpu.wake(&extra));
    ASTIA_CHECK(extra.state() == thread_state::runnable);
    ASTIA_CHECK(!extra.queued());
    ASTIA_CHECK(extra.wake_pending());
    ASTIA_CHECK(cpu.queue.deferred_wake_count() == 1);

    for (u32 i = 0; i < 8 && extra.run_count == 0; ++i) {
        ASTIA_CHECK(cpu.dispatch());
    }

    ASTIA_CHECK(extra.run_count == 1);
    ASTIA_CHECK(!extra.wake_pending());
}

ASTIA_TEST(wake_saturated_queue_does_not_enqueue_the_same_thread_twice) {
    fixture     cpu;
    fake_thread queued[4];
    fake_thread extra;

    cpu.fill(queued, 4);
    extra.state(thread_state::blocked);

    ASTIA_CHECK(cpu.wake(&extra));
    ASTIA_CHECK(cpu.wake(&extra));
    ASTIA_CHECK(cpu.wake(&extra));

    ASTIA_CHECK(cpu.queue.size() == 4);
    ASTIA_CHECK(cpu.queue.deferred_wake_count() == 1);
}

// Negative control: the pre-fix admission (mark runnable, then plain insert)
// leaves the thread runnable, unqueued, and not deferred.  Nothing will ever
// run it, which is the bug; the deferred path above cannot produce this state.
ASTIA_TEST(wake_without_overflow_loses_the_wake) {
    fixture     cpu;
    fake_thread queued[4];
    fake_thread extra;

    cpu.fill(queued, 4);

    extra.state(thread_state::runnable);

    ASTIA_CHECK(!cpu.queue.insert(&extra, policy_of(&extra)));
    ASTIA_CHECK(extra.state() == thread_state::runnable);
    ASTIA_CHECK(!extra.queued());
    ASTIA_CHECK(!extra.wake_pending());
    ASTIA_CHECK(cpu.queue.deferred_wake_count() == 0);
}

ASTIA_TEST(full_queue_stress_never_loses_or_duplicates_a_wake) {
    fixture     cpu;
    fake_thread values[12];

    for (fake_thread& value : values) {
        value.state(thread_state::blocked);
    }

    for (fake_thread& value : values) {
        ASTIA_CHECK(cpu.wake(&value));
    }

    // Every wake was either queued or deferred, and no second wake duplicated
    // an entry.
    for (fake_thread& value : values) {
        ASTIA_CHECK(cpu.wake(&value));
    }

    ASTIA_CHECK(cpu.queue.size() + cpu.queue.deferred_wake_count() == 12);

    for (u32 step = 0; step < 64; ++step) {
        (void) cpu.dispatch();

        bool all_ran = true;

        for (const fake_thread& value : values) {
            all_ran = all_ran && value.run_count == 1;
        }

        if (all_ran)
            break;
    }

    for (const fake_thread& value : values) {
        ASTIA_CHECK(value.run_count == 1);
    }

    ASTIA_CHECK(cpu.queue.size() == 0);
    ASTIA_CHECK(cpu.queue.deferred_wake_count() == 0);
}

ASTIA_TEST(requeue_at_capacity_runs_the_deferred_wake_instead_of_starving_it) {
    fixture     cpu;
    fake_thread queued[4];
    fake_thread previous;
    fake_thread extra;

    cpu.fill(queued, 4);

    previous.state(thread_state::running);
    extra.state(thread_state::blocked);

    ASTIA_CHECK(cpu.wake(&extra));

    const auto result =
        cpu.queue.requeue(&previous, policy_of(&previous), true, eligible, policy_of);

    ASTIA_CHECK(result.queued);
    ASTIA_CHECK(result.next == &extra);
    ASTIA_CHECK(previous.queued());
    ASTIA_CHECK(!extra.queued());
    ASTIA_CHECK(!extra.wake_pending());

    // The entry the handoff displaced is deferred, not dropped.
    ASTIA_CHECK(cpu.queue.size() == 4);
    ASTIA_CHECK(cpu.queue.deferred_wake_count() == 1);
}

ASTIA_TEST(deferred_wake_runs_even_when_the_queue_emptied) {
    fixture     cpu;
    fake_thread queued[4];
    fake_thread extra;

    cpu.fill(queued, 4);
    extra.state(thread_state::blocked);
    ASTIA_CHECK(cpu.wake(&extra));

    for (u32 slot = 0; slot < queue_type::capacity; ++slot) {
        ASTIA_CHECK(cpu.queue.erase(slot) != nullptr);
    }

    ASTIA_CHECK(cpu.queue.size() == 0);
    ASTIA_CHECK(cpu.queue.deferred_wake_count() == 1);

    ASTIA_CHECK(cpu.dispatch());
    ASTIA_CHECK(extra.run_count == 1);
}

ASTIA_TEST(deferred_wake_for_a_thread_that_stopped_again_is_retried) {
    fixture     cpu;
    fake_thread queued[4];
    fake_thread extra;

    cpu.fill(queued, 4);
    extra.state(thread_state::blocked);

    ASTIA_CHECK(cpu.wake(&extra));
    ASTIA_CHECK(extra.wake_pending());

    // A process stop parks the thread again while its wake is still recorded.
    extra.state(thread_state::blocked);

    ASTIA_CHECK(cpu.dispatch());
    ASTIA_CHECK(extra.wake_pending());
    ASTIA_CHECK(cpu.queue.deferred_wake_count() == 1);

    extra.state(thread_state::runnable);

    for (u32 i = 0; i < 8 && extra.run_count == 0; ++i) {
        ASTIA_CHECK(cpu.dispatch());
    }

    ASTIA_CHECK(extra.run_count == 1);
}
