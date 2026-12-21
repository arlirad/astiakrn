#pragma once

#include <astia/common.hpp>

#include "run_queue.hpp"

namespace astia::proc {
    /// Per-CPU runnable set.  It ties a thread to its run-queue slot and adds
    /// the deferred-wake overflow that keeps the scheduler's core invariant:
    ///
    ///     a thread marked runnable is queued, or its wake is recorded on the
    ///     deferred list and a later dispatch that frees a slot inserts it.
    ///
    /// Callers hold the owning CPU's lock for every mutating operation.
    template <typename Value, u32 Capacity>
    class runnable_queue {
        public:
        static constexpr u32 none     = run_queue<Value, Capacity>::none;
        static constexpr u32 capacity = Capacity;

        using policy    = typename run_queue<Value, Capacity>::policy;
        using admission = typename run_queue<Value, Capacity>::admission;

        struct requeue_result {
            Value* next   = nullptr;
            bool   queued = false;
        };

        u32 size() const {
            return _queue.size();
        }

        u64 virtual_clock() const {
            return _queue.virtual_clock();
        }

        /// Move this CPU's virtual clock to the running thread's vruntime.
        /// Called by the scheduler after charging the current thread, so a
        /// later wakeup is placed in the epoch that is actually executing.
        void advance_virtual_clock(u64 running_vruntime) {
            _queue.advance_virtual_clock(running_vruntime);
        }

        bool empty() const {
            return _queue.empty();
        }

        u64 probes() const {
            return _queue.probes();
        }

        bool contains(u32 slot) const {
            return _queue.contains(slot);
        }

        Value* value_at(u32 slot) const {
            return _queue.value_at(slot);
        }

        u64 sequence_at(u32 slot) const {
            return _queue.sequence_at(slot);
        }

        u32 deferred_wake_count() const {
            return _queue.deferred_wake_count();
        }

        bool is_deferred_wake(const Value* value) const {
            return _queue.is_deferred_wake(value);
        }

        template <typename Function>
        void for_each(Function&& function) const {
            _queue.for_each(static_cast<Function&&>(function));
        }

        template <typename Predicate>
        bool any(Predicate&& predicate) const {
            return _queue.any(static_cast<Predicate&&>(predicate));
        }

        /// Admit `value` to the queue, or record its wake when the queue is
        /// saturated.  Returns false only when no admission is possible; an
        /// already deferred value is accepted without being queued twice.
        bool enqueue(Value* value, const policy& bounds) {
            if (value == nullptr)
                return false;

            if (value->wake_pending())
                return true;

            if (reactivate(value, bounds) || insert(value, bounds))
                return true;

            return _queue.defer_wake(value);
        }

        /// Re-admit `value`.  `clamp` bounds a woken thread's stale credit
        /// against the queue clock; a preemption requeue passes false so the
        /// running thread keeps its nice-weighted position.
        bool reactivate(Value* value, const policy& bounds, bool clamp = true) {
            if (value == nullptr)
                return false;

            const u32 slot = value->run_slot();

            if (!value->queued() || _queue.value_at(slot) != value)
                return false;

            return _queue.reactivate(slot, bounds, clamp);
        }

        bool insert(Value* value, const policy& bounds, bool clamp = true) {
            if (value == nullptr)
                return false;

            const u32 slot = _queue.insert(value, bounds, clamp);
            if (slot == none)
                return false;

            value->queued(true);
            value->run_slot(slot);

            return true;
        }

        /// Remove `slot` and clear the owner's bookkeeping.  Returns the value
        /// that occupied the slot, or null when it was empty.
        Value* erase(u32 slot) {
            Value* value = _queue.value_at(slot);
            if (value == nullptr)
                return nullptr;

            _queue.erase(slot);
            detach(value);

            return value;
        }

        /// Move every runnable value to `target` in dispatch order, with the
        /// deferred FIFO appended after the queued values.  `on_move` runs
        /// once per value before it is admitted to `target`, so the caller can
        /// retarget its owner.  A value the target cannot queue is recorded on
        /// its deferred list, never dropped or duplicated.  Callers hold both
        /// queues' locks.
        template <typename PolicyFor, typename OnMove>
        u32 move_all_to(runnable_queue& target, PolicyFor&& policy_for,
                        OnMove&& on_move) {
            if (&target == this)
                return 0;

            u32 moved = 0;

            auto always = [](Value*) { return true; };

            while (Value* value = _queue.pick(always)) {
                detach(value);
                on_move(value);

                if (!target.insert(value, policy_for(value)))
                    (void) target.defer_wake(value);

                ++moved;
            }

            while (Value* value = _queue.take_deferred_wake()) {
                on_move(value);

                if (!target.insert(value, policy_for(value)))
                    (void) target.defer_wake(value);

                ++moved;
            }

            return moved;
        }

        /// Put `value` back on the deferred list.  Returns false when it is
        /// null or already recorded.
        bool defer_wake(Value* value) {
            return _queue.defer_wake(value);
        }

        Value* take_deferred_wake() {
            return _queue.take_deferred_wake();
        }

        /// Pick the next eligible value, then let deferred wakes take any
        /// slots the pick released.  When nothing was queued, a drained wake
        /// is picked immediately so an idle CPU does not have to wait for the
        /// next tick to run it.
        template <typename Eligible, typename PolicyFor>
        Value* pick(Eligible&& eligible, PolicyFor&& policy_for) {
            Value* value = _queue.pick(eligible);
            if (value != nullptr) {
                detach(value);
                drain_deferred(static_cast<Eligible&&>(eligible),
                               static_cast<PolicyFor&&>(policy_for));

                return value;
            }

            drain_deferred(static_cast<Eligible&&>(eligible),
                           static_cast<PolicyFor&&>(policy_for));

            value = _queue.pick(eligible);
            if (value != nullptr)
                detach(value);

            return value;
        }

        /// Requeue `previous` after a yield and choose what runs next.  The
        /// run queue holds no slot for the running value, so a saturated queue
        /// hands the next turn to the value `pick` would have chosen.  When a
        /// deferred wake is waiting, that wake runs instead and the pick goes
        /// back on the deferred list, so sustained pressure cannot starve it.
        template <typename Eligible, typename PolicyFor>
        requeue_result requeue(Value* previous, const policy& bounds, bool voluntary,
                               Eligible&& eligible, PolicyFor&& policy_for) {
            if (previous == nullptr)
                return {};

            if (reactivate(previous, bounds, false)) {
                Value* next = pick(eligible, policy_for);

                if (!voluntary || next != previous)
                    return {.next = next, .queued = true};

                next = pick(eligible, policy_for);
                if (next == nullptr)
                    return {.next = previous, .queued = false};

                (void) insert(previous, bounds, false);

                return {.next = next, .queued = true};
            }

            const admission admitted =
                _queue.insert_or_handoff(previous, bounds, eligible, false);

            if (admitted.slot == none)
                return {};

            previous->queued(true);
            previous->run_slot(admitted.slot);

            if (admitted.next != nullptr) {
                detach(admitted.next);

                if (Value* deferred = take_deferred_wake()) {
                    if (eligible(deferred)) {
                        (void) defer_wake(admitted.next);

                        return {.next = deferred, .queued = true};
                    }

                    (void) defer_wake(deferred);
                }

                return {.next = admitted.next, .queued = true};
            }

            Value* next = pick(eligible, policy_for);

            if (!voluntary || next != previous)
                return {.next = next, .queued = true};

            next = pick(eligible, policy_for);
            if (next == nullptr)
                return {.next = previous, .queued = false};

            (void) insert(previous, bounds, false);

            return {.next = next, .queued = true};
        }

        private:
        void detach(Value* value) {
            value->queued(false);
            value->run_slot(none);
        }

        template <typename Eligible, typename PolicyFor>
        void drain_deferred(Eligible&& eligible, PolicyFor&& policy_for) {
            u32 budget = _queue.deferred_wake_count();
            u32 free   = Capacity - _queue.size();

            while (budget-- > 0 && free > 0) {
                Value* value = take_deferred_wake();
                if (value == nullptr)
                    return;

                if (!eligible(value)) {
                    (void) defer_wake(value);

                    continue;
                }

                if (!insert(value, policy_for(value))) {
                    (void) defer_wake(value);

                    return;
                }

                --free;
            }
        }

        run_queue<Value, Capacity> _queue;
    };
} // namespace astia::proc
