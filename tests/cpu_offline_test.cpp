// CPU-offline migration of runnable state.  This drives the same
// runnable_queue and wake state machine the scheduler uses, with a local
// online flag standing in for the per-CPU lifecycle.

#include "runnable_queue.hpp"
#include "support/test.hpp"
#include "wake_policy.hpp"

#include <atomic>
#include <mutex>
#include <thread>

namespace {
    using namespace astia;
    using proc::runnable_queue;
    using proc::thread_state;

    constexpr u32 capacity = 4;

    struct fake_thread {
        thread_state state_value  = thread_state::blocked;
        bool         queued_value = false;
        u32          slot_value   = runnable_queue<fake_thread, capacity>::none;
        bool         pending      = false;
        fake_thread* next         = nullptr;
        u64          vruntime     = 0;
        u8           priority     = 0;
        bool         realtime     = false;
        u32          owner        = 0;
        u32          run_count    = 0;
        u32          admitted     = 0;
        u32          marker       = 0;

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

        bool has_pending_resume() const {
            return pending;
        }

        bool parked() const {
            return false;
        }

        fake_thread* wake_next() const {
            return next;
        }

        void wake_next(fake_thread* value) {
            next = value;
        }

        u32 cpu_owner() const {
            return owner;
        }

        void cpu_owner(u32 value) {
            owner = value;
        }
    };

    using queue_type = runnable_queue<fake_thread, capacity>;

    queue_type::policy policy_of(const fake_thread* value) {
        return {.vruntime = value->vruntime,
                .priority = value->priority,
                .realtime = value->realtime};
    }

    bool eligible(fake_thread* value) {
        return value->state() == thread_state::runnable;
    }

    struct cpu_model {
        queue_type queue;
        u32        index  = 0;
        bool       online = true;
    };

    void reset(fake_thread& value, u32 owner) {
        value.state_value  = thread_state::blocked;
        value.queued_value = false;
        value.slot_value   = queue_type::none;
        value.pending      = false;
        value.next         = nullptr;
        value.vruntime     = 0;
        value.priority     = 0;
        value.realtime     = false;
        value.owner        = owner;
        value.run_count    = 0;
        value.admitted     = 0;
        value.marker       = 0;
    }

    void fill(cpu_model& cpu, fake_thread* values, u32 count) {
        for (u32 i = 0; i < count; ++i) {
            values[i].state_value = thread_state::runnable;
            values[i].vruntime    = i;
            values[i].owner       = cpu.index;

            ASTIA_CHECK(cpu.queue.enqueue(&values[i], policy_of(&values[i])));
        }
    }

    bool wake(cpu_model& cpu, fake_thread* value) {
        return proc::wake_thread(value, [&cpu](fake_thread* target) {
            if (!cpu.online)
                return false;

            return cpu.queue.enqueue(target, policy_of(target));
        });
    }

    u32 offline(cpu_model& source, cpu_model& target) {
        ASTIA_CHECK(source.online);
        ASTIA_CHECK(target.online);
        ASTIA_CHECK(source.index != target.index);

        const u32 moved = source.queue.move_all_to(
            target.queue, policy_of,
            [&target](fake_thread* value) { value->owner = target.index; });

        source.online = false;

        return moved;
    }

    u32 dispatch_all(cpu_model& cpu, fake_thread** log = nullptr,
                     u32* log_count = nullptr) {
        u32 count = 0;

        while (fake_thread* value = cpu.queue.pick(eligible, policy_of)) {
            value->state_value = thread_state::dead;

            ++value->run_count;

            if (log != nullptr)
                log[(*log_count)++] = value;

            ++count;
        }

        return count;
    }

    u32 runnable_count(const cpu_model& cpu) {
        return cpu.queue.size() + cpu.queue.deferred_wake_count();
    }
} // namespace

ASTIA_TEST(offline_migrates_deferred_wakes_in_order) {
    cpu_model source;
    cpu_model target;

    target.index = 1;

    fake_thread queued[capacity];
    fake_thread extra[5];

    fill(source, queued, capacity);

    u32 order = 0;

    for (fake_thread& value : extra) {
        reset(value, source.index);

        value.admitted = order++;
        value.marker   = 1;

        ASTIA_CHECK(wake(source, &value));
    }

    ASTIA_CHECK(source.queue.deferred_wake_count() == 5);
    ASTIA_CHECK(runnable_count(source) == capacity + 5);

    ASTIA_CHECK(offline(source, target) == capacity + 5);
    ASTIA_CHECK(source.online == false);
    ASTIA_CHECK(runnable_count(source) == 0);
    ASTIA_CHECK(runnable_count(target) == capacity + 5);

    fake_thread* log[capacity + 5]{};

    u32 logged = 0;

    ASTIA_CHECK(dispatch_all(target, log, &logged) == capacity + 5);

    for (fake_thread& value : queued) {
        ASTIA_CHECK(value.run_count == 1);
    }

    for (fake_thread& value : extra) {
        ASTIA_CHECK(value.run_count == 1);
    }

    u32  previous = 0;
    bool first    = true;

    for (u32 i = 0; i < logged; ++i) {
        fake_thread* value = log[i];

        if (value->marker == 0)
            continue;

        if (!first)
            ASTIA_CHECK(value->admitted > previous);

        previous = value->admitted;
        first    = false;
    }

    ASTIA_CHECK(runnable_count(target) == 0);

    source.online = true;

    fake_thread after;

    reset(after, source.index);

    ASTIA_CHECK(wake(source, &after));
    ASTIA_CHECK(after.queued());
    ASTIA_CHECK(dispatch_all(source) == 1);
    ASTIA_CHECK(after.run_count == 1);
}

ASTIA_TEST(offline_with_an_empty_deferred_list_migrates_queued_threads) {
    cpu_model source;
    cpu_model target;

    target.index = 1;

    fake_thread values[3];

    fill(source, values, 3);

    ASTIA_CHECK(source.queue.deferred_wake_count() == 0);
    ASTIA_CHECK(offline(source, target) == 3);
    ASTIA_CHECK(runnable_count(source) == 0);
    ASTIA_CHECK(source.queue.deferred_wake_count() == 0);
    ASTIA_CHECK(runnable_count(target) == 3);

    ASTIA_CHECK(dispatch_all(target) == 3);

    for (fake_thread& value : values) {
        ASTIA_CHECK(value.run_count == 1);
    }
}

ASTIA_TEST(offline_of_an_empty_cpu_is_a_no_op_and_the_cpu_returns) {
    cpu_model source;
    cpu_model target;

    target.index = 1;

    ASTIA_CHECK(offline(source, target) == 0);
    ASTIA_CHECK(source.online == false);
    ASTIA_CHECK(runnable_count(target) == 0);

    source.online = true;

    fake_thread value;

    reset(value, source.index);

    ASTIA_CHECK(wake(source, &value));
    ASTIA_CHECK(dispatch_all(source) == 1);
    ASTIA_CHECK(value.run_count == 1);
}

ASTIA_TEST(offline_online_churn_never_loses_or_duplicates_a_wake) {
    cpu_model first;
    cpu_model second;

    first.index  = 0;
    second.index = 1;

    fake_thread queued[capacity];
    fake_thread extra;

    for (u32 round = 0; round < 256; ++round) {
        cpu_model& active = round % 2 == 0 ? first : second;
        cpu_model& other  = round % 2 == 0 ? second : first;

        ASTIA_CHECK(active.online);
        ASTIA_CHECK(other.online);
        ASTIA_CHECK(runnable_count(active) == 0);
        ASTIA_CHECK(runnable_count(other) == 0);

        for (fake_thread& value : queued) {
            reset(value, active.index);
        }

        fill(active, queued, capacity);

        reset(extra, active.index);

        ASTIA_CHECK(wake(active, &extra));
        ASTIA_CHECK(active.queue.deferred_wake_count() == 1);

        ASTIA_CHECK(offline(active, other) == capacity + 1);
        ASTIA_CHECK(runnable_count(active) == 0);

        active.online = true;

        ASTIA_CHECK(dispatch_all(other) == capacity + 1);

        for (fake_thread& value : queued) {
            ASTIA_CHECK(value.run_count == 1);
        }

        ASTIA_CHECK(extra.run_count == 1);
        ASTIA_CHECK(!extra.queued());
        ASTIA_CHECK(!extra.wake_pending());
    }
}

ASTIA_TEST(concurrent_wakes_while_the_cpu_goes_offline_are_not_stranded) {
    constexpr u32 contenders = 24;

    cpu_model source;
    cpu_model target;

    target.index = 1;

    fake_thread queued[capacity];

    fill(source, queued, capacity);

    std::mutex source_lock;
    std::mutex target_lock;

    auto lock_offline = [&] {
        if (source.index < target.index) {
            source_lock.lock();
            target_lock.lock();
        }
        else {
            target_lock.lock();
            source_lock.lock();
        }
    };

    auto unlock_offline = [&] {
        target_lock.unlock();
        source_lock.unlock();
    };

    std::atomic<bool> start{false};
    std::atomic<u32>  admitted{0};

    fake_thread threads[contenders];

    bool succeeded[contenders]{};

    for (u32 i = 0; i < contenders; ++i) {
        reset(threads[i], source.index);

        threads[i].marker = 1;
    }

    auto wake_one = [&](u32 i) {
        while (!start.load(std::memory_order_acquire)) {
        }

        std::lock_guard<std::mutex> guard(source_lock);

        if (!source.online)
            return;

        if (!proc::wake_thread(&threads[i], [&](fake_thread* value) {
                return source.queue.enqueue(value, policy_of(value));
            }))
            return;

        succeeded[i]        = true;
        threads[i].admitted = admitted.fetch_add(1, std::memory_order_relaxed);
    };

    std::thread workers[contenders];

    for (u32 i = 0; i < contenders; ++i) {
        workers[i] = std::thread(wake_one, i);
    }

    std::thread offliner([&] {
        while (!start.load(std::memory_order_acquire)) {
        }

        lock_offline();

        if (source.online && target.online) {
            ASTIA_CHECK((source.queue.move_all_to(
                            target.queue, policy_of, [&](fake_thread* value) {
                                value->owner = target.index;
                            })) == capacity + admitted.load(std::memory_order_acquire));

            source.online = false;
        }

        unlock_offline();
    });

    start.store(true, std::memory_order_release);

    for (std::thread& worker : workers) {
        worker.join();
    }

    offliner.join();

    ASTIA_CHECK(!source.online);
    ASTIA_CHECK(runnable_count(source) == 0);

    u32 succeeded_count = 0;

    for (u32 i = 0; i < contenders; ++i) {
        if (succeeded[i]) {
            ++succeeded_count;
            ASTIA_CHECK(threads[i].queued() || threads[i].wake_pending());
        }
        else {
            ASTIA_CHECK(threads[i].state() == thread_state::blocked);
            ASTIA_CHECK(!threads[i].queued());
            ASTIA_CHECK(!threads[i].wake_pending());
        }
    }

    ASTIA_CHECK(runnable_count(target) == capacity + succeeded_count);

    // Once the CPU is offline a new wake is refused cleanly instead of
    // marking the thread runnable with nowhere to run.
    fake_thread late;

    reset(late, source.index);

    ASTIA_CHECK(!proc::wake_thread(&late, [&](fake_thread* value) {
        return source.online && source.queue.enqueue(value, policy_of(value));
    }));
    ASTIA_CHECK(late.state() == thread_state::blocked);
    ASTIA_CHECK(!late.queued());
    ASTIA_CHECK(!late.wake_pending());

    fake_thread* log[capacity + contenders]{};

    u32 logged = 0;

    ASTIA_CHECK(dispatch_all(target, log, &logged) == capacity + succeeded_count);

    for (fake_thread& value : queued) {
        ASTIA_CHECK(value.run_count == 1);
    }

    u32  previous = 0;
    bool first    = true;

    for (u32 i = 0; i < logged; ++i) {
        fake_thread* value = log[i];

        if (value->marker == 0)
            continue;

        if (!first)
            ASTIA_CHECK(value->admitted > previous);

        previous = value->admitted;
        first    = false;
    }

    for (u32 i = 0; i < contenders; ++i) {
        if (succeeded[i])
            ASTIA_CHECK(threads[i].run_count == 1);
        else
            ASTIA_CHECK(threads[i].run_count == 0);
    }

    ASTIA_CHECK(runnable_count(target) == 0);
}

ASTIA_TEST(repeated_offline_cycles_retarget_each_admission) {
    cpu_model source;
    cpu_model target;

    target.index = 1;

    fake_thread queued[capacity];

    fill(source, queued, capacity);

    // The first migration moves the queued values and leaves the CPU online
    // long enough for a wake to land; the second offline drains it again.
    ASTIA_CHECK(offline(source, target) == capacity);

    source.online = true;

    fake_thread extra;

    reset(extra, source.index);

    ASTIA_CHECK(wake(source, &extra));
    ASTIA_CHECK(extra.queued());

    ASTIA_CHECK(offline(source, target) == 1);
    ASTIA_CHECK(runnable_count(target) == capacity + 1);

    ASTIA_CHECK(dispatch_all(target) == capacity + 1);

    for (fake_thread& value : queued) {
        ASTIA_CHECK(value.run_count == 1);
    }

    ASTIA_CHECK(extra.run_count == 1);
}
