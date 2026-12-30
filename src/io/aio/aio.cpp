#include "aio.hpp"

#include <astia/api/errno.h>
#include <astia/arch/cpu.hpp>
#include <astia/arch/platform.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/timer.hpp>
#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>

#include "dispatch.hpp"
#include "memory.hpp"
#include "ready_list.hpp"
#include "ring.hpp"
#include "runner.hpp"

namespace astia::io::aio {
    namespace {
        ready_list& ready_files() {
            return detail::state().ready_files;
        }

        void note_ready_file(const io_device* dev) {
            if (dev == nullptr)
                return;

            // Note the device even when its queue is momentarily empty: a
            // request popped for submission is not parked again until
            // submit() returns, and its completion interrupt can land in that
            // window.  Dropping the notification here would lose the wakeup
            // once the request is re-queued.  Service on an empty queue is a
            // no-op.
            const auto device = dev->self_reference();
            if (!device)
                return;

            ready_files().note(device);
        }

        void service_ready_files() {
            // A queue that still has parked work is re-noted by service():
            // poll-driven backends make progress only when submit() runs
            // again on the next task tick.
            ready_files().service();
        }
    }

    void set_user_memory_adapter(const user_memory_adapter& adapter) {
        detail::state().user_memory = adapter;
    }

    const user_memory_adapter& user_memory() {
        return detail::state().user_memory;
    }

    void prune_deferred_ready() {
        ready_files().prune();
    }

    using namespace ring;

    long io_setup(u32 entries, u32 flags, astia_rings** out) {
        return ring::setup(entries, flags, out);
    }

    long io_destroy(astia_rings* ring) {
        return ring::destroy(ring);
    }

    long io_submit(astia_rings* ring, u32 to_submit) {
        io_process_deferred_ready();

        ring_guard           pool_guard(ring_pool_lock());
        mm::shptr<ring_slot> slot = slot_of(ring);

        if (!slot || !ring_layout_ok(*slot, ring))
            return -EINVAL;

        const u64 lifecycle_generation =
            slot->lifecycle_generation.load(astia::memory_order::acquire);

        // The slot keepalive pins it while the submitter runs.  The pool is
        // needed only for lookup/lifetime, not for dispatch or CQ work, so
        // it is dropped before the slot lock (ring_lock -> pool only).
        pool_guard.release_lock();

        u32 consumed = 0;

        {
            ring_guard guard(slot->lock);

            if (!slot->used || slot->state != ring_slot::lifecycle::active ||
                slot->lifecycle_generation.load(astia::memory_order::acquire) !=
                    lifecycle_generation ||
                !ring_layout_ok(*slot, ring) || !slot->layout.sq_cursors_ok(slot->map))
                return -EINVAL;
        }

        // Retry publication may signal the owner and wake userspace.  It
        // owns its own short state claims and must run without slot->lock.
        dispatch::retry_pending(*slot, rings_of(*slot));

        while (consumed < to_submit) {
            astia_sqe s{};

            u32 head             = 0;
            u32 tail             = 0;
            u64 claim_generation = 0;

            {
                ring_guard guard(slot->lock);

                if (!slot->used || slot->state != ring_slot::lifecycle::active ||
                    slot->lifecycle_generation.load(astia::memory_order::acquire) !=
                        lifecycle_generation ||
                    !ring_layout_ok(*slot, ring) || slot->sq_claimed ||
                    !slot->layout.sq_cursors_ok(slot->map))
                    break;

                astia_sq_ring* sq = slot->layout.sq(slot->map);

                tail = astia::atomic_ref(sq->tail).load(astia::memory_order::acquire);
                head = astia::atomic_ref(sq->head).load(astia::memory_order::relaxed);

                if (tail - head > slot->layout.sq_entries)
                    return -EINVAL;

                if (head == tail)
                    break;

                s                         = *slot->layout.sqe(slot->map, head);
                slot->sq_claimed          = true;
                slot->sq_claim_head       = head;
                slot->sq_claim_generation = ++slot->generation;
                claim_generation          = slot->sq_claim_generation;
            }

            // Handlers may call files, devices, completion callbacks, and
            // nested AIO entry points.  The ring is only claimed again to
            // commit the SQ head after the handler returns.
            if (!dispatch::dispatch_one(*slot, ring, s)) {
                ring_guard guard(slot->lock);

                if (slot->sq_claimed && slot->sq_claim_head == head)
                    slot->sq_claimed = false;

                break;
            }

            {
                ring_guard guard(slot->lock);

                if (!slot->used || slot->state != ring_slot::lifecycle::active ||
                    !slot->sq_claimed || slot->sq_claim_head != head ||
                    slot->sq_claim_generation != claim_generation) {
                    if (slot->sq_claimed && slot->sq_claim_head == head &&
                        slot->sq_claim_generation == claim_generation)
                        slot->sq_claimed = false;

                    break;
                }

                astia_sq_ring* sq = slot->layout.sq(slot->map);

                astia::atomic_ref(sq->head).store(head + 1, astia::memory_order::release);

                slot->sq_claimed = false;
            }

            ++consumed;
        }

        parked_cleanup cleanup{};

        {
            ring_guard guard(slot->lock);

            if (detail::state().parked_total.load(astia::memory_order::acquire) != 0)
                reap_completed(*slot, cleanup);
        }

        cleanup.release();
        cq_retrigger(*slot);

        return static_cast<long>(consumed);
    }

    bool io_allow_kernel_buffers(astia_rings* ring) {
        ring_guard           pool_guard(ring_pool_lock());
        mm::shptr<ring_slot> slot = slot_of(ring);

        if (!slot || slot->owner.get() != proc::current_process())
            return false;

        const u64 lifecycle_generation =
            slot->lifecycle_generation.load(astia::memory_order::acquire);

        pool_guard.release_lock();

        ring_guard ring_lock_guard(slot->lock);

        if (!slot->used || slot->state != ring_slot::lifecycle::active ||
            slot->owner.get() != proc::current_process() ||
            slot->lifecycle_generation.load(astia::memory_order::acquire) !=
                lifecycle_generation ||
            !ring_handle_ok(*slot, ring))
            return false;

        slot->kernel_buffers = true;

        return true;
    }

    void io_device_ready(i32 fd) {
        proc::process* current        = proc::current_process();
        auto           current_handle = current == nullptr ? mm::shptr<fs::open_file>{}
                                                           : current->descriptor(fd_t{fd});
        if (!current_handle)
            return;

        io_device_ready_context(current_handle->parent().get());
    }

    void io_device_ready_context(const io_device* dev) {
        io_device_ready_context_except(dev, ~u64{0});
    }

    void io_device_ready_context_except(const io_device* dev, u64 excluded_user_data) {
        if (dev == nullptr)
            return;

        note_device_ready(dev);

        u64 rings = ring::parked_ring_bitmap();

        while (rings != 0) {
            const u32 i = static_cast<u32>(__builtin_ctzll(rings));

            rings &= rings - 1;

            ring_guard           pool_guard(ring_pool_lock());
            mm::shptr<ring_slot> slot_ptr = ring::slot_at(i);

            if (!slot_ptr)
                continue;

            pool_guard.release_lock();

            ring_guard guard(slot_ptr->lock);

            if (!slot_ptr->used || slot_ptr->state != ring_slot::lifecycle::active ||
                slot_ptr->reclaiming.load(astia::memory_order::acquire))
                continue;

            u64 parked = ring::parked_mask(*slot_ptr);

            while (parked != 0) {
                const u32 p = static_cast<u32>(__builtin_ctzll(parked));

                parked &= parked - 1;

                parked_op& op = slot_ptr->park[p];

                if (op.used && op.type == parked_op::kind::operation && !op.done &&
                    op.handle && op.handle->parent().get() == dev &&
                    op.operation->request().user_data() != excluded_user_data)
                    op.device_ready = true;
            }
        }

        note_ready_file(dev);

        if (::astia::arch::cpu::in_interrupt())
            ::astia::arch::cpu::request_local_reschedule();
    }

    namespace {
        /// A process that exited with detached operations left the ring in
        /// place until they finish.  Once the last one publishes, tear the
        /// slot down from task context.
        bool parked_claimed(const ring_slot& slot) {
            for (u32 i = 0; i < parked_operation_slots; ++i) {
                if (slot.park[i].owner != parked_op::claim::none)
                    return true;
            }

            return false;
        }

        void reclaim_detached_slots() {
            for (u32 i = 0; i < kernel_ring_slot_count; ++i) {
                ring_guard           pool_guard(ring_pool_lock());
                mm::shptr<ring_slot> slot = ring::slot_at(i);

                if (!slot)
                    continue;

                pool_guard.release_lock();

                {
                    ring_guard guard(slot->lock);

                    if (!slot->detached_reclaim ||
                        slot->state != ring_slot::lifecycle::reclaiming ||
                        slot->reclaim_in_progress || slot->sq_claimed ||
                        parked_claimed(*slot) ||
                        slot->detached_ops.load(astia::memory_order::acquire) != 0 ||
                        slot->continuation_ops.load(astia::memory_order::acquire) != 0)
                        continue;

                    slot->reclaim_in_progress = true;

                    slot->reclaiming.store(true, astia::memory_order::release);
                }

                parked_cleanup cleanup{};

                {
                    ring_guard guard(slot->lock);

                    reap_completed(*slot, cleanup);
                }

                unmap_ring_user(*slot, slot->owner.get());
                clear_slot(*slot, cleanup);
                cleanup.release();

                {
                    ring_guard pool_flip(ring_pool_lock());

                    slot->reclaiming.store(false, astia::memory_order::release);

                    ring::retire(slot->pool_index);
                }
            }
        }
    } // namespace

    void io_service_ready_direct(const void* exclude) {
        const u32 cpu = arch::cpu::current_index();

        if (cpu >= arch::platform::max_cpu_count)
            return;

        static u8 depth[arch::platform::max_cpu_count]{};

        if (depth[cpu] != 0)
            return;

        depth[cpu] = 1;

        ready_files().service_direct(exclude);

        depth[cpu] = 0;
    }

    void io_process_deferred_ready() {
        // Discovery is lock-free: the counters are nonzero only while some
        // ring has work the scans could act on, so an idle submit touches no
        // ring-pool lock at all.
        if (detail::state().reclaim_pending.load(astia::memory_order::acquire) != 0)
            reclaim_detached_slots();

        service_ready_files();

        if (detail::state().parked_total.load(astia::memory_order::acquire) == 0)
            return;

        u64 rings = ring::parked_ring_bitmap();

        while (rings != 0) {
            const u32 i = static_cast<u32>(__builtin_ctzll(rings));

            rings &= rings - 1;

            // One pool lookup per ring with parked operations, not per parked
            // slot: unused rings and unused park slots are skipped by the
            // per-ring bitmaps.
            ring_guard           pool_guard(ring_pool_lock());
            mm::shptr<ring_slot> slot_ptr = ring::slot_at(i);

            if (!slot_ptr || !slot_ptr->used || !slot_ptr->owner)
                continue;

            ring_slot& slot = *slot_ptr;

            pool_guard.release_lock();

            u64 parked = ring::parked_mask(slot);

            while (parked != 0) {
                const u32 p = static_cast<u32>(__builtin_ctzll(parked));

                parked &= parked - 1;

                bool complete = false;
                bool resume   = false;

                parked_op::claim claimed  = parked_op::claim::none;
                proc::process*   op_owner = nullptr;

                u64 generation = 0;

                {
                    ring_guard guard(slot.lock);

                    parked_op& op = slot.park[p];

                    if (slot.used && slot.state == ring_slot::lifecycle::active &&
                        !slot.reclaiming.load(astia::memory_order::acquire) && op.used &&
                        op.operation != nullptr &&
                        op.type == parked_op::kind::operation && !op.done &&
                        op.owner == parked_op::claim::none && !op.resuming &&
                        (op.device_ready || op.sleep_ready ||
                         op.operation->request().timeout_expired() ||
                         op.operation->request().poll_wakeup())) {
                        op.device_ready     = false;
                        op_owner            = slot.owner.get();
                        generation          = op.generation;
                        complete            = op.sleep_ready;
                        op.sleep_ready      = false;
                        resume              = !complete;
                        claimed             = complete ? parked_op::claim::completion
                                                       : parked_op::claim::resume;
                        op.owner            = claimed;
                        op.claim_generation = generation;
                    }
                }

                if (complete)
                    dispatch::complete_control(op_owner, rings_of(slot), slot.park[p], 0,
                                               generation, claimed);
                else if (resume)
                    dispatch::resume_parked(op_owner, rings_of(slot), slot.park[p], &slot,
                                            generation, claimed);
            }

            cq_retrigger(slot);
        }
    }

    void io_interrupt_process(proc::process* owner, i32 result) {
        if (owner == nullptr)
            return;

        u8        indices[kernel_ring_slot_count]{};
        const u32 count =
            ring::owner_ring_indices(owner, indices, kernel_ring_slot_count);

        for (u32 j = 0; j < count; ++j) {
            ring_guard           pool_guard(ring_pool_lock());
            mm::shptr<ring_slot> slot_ptr = ring::slot_at(indices[j]);

            if (!slot_ptr || !slot_ptr->used || slot_ptr->owner.get() != owner)
                continue;

            const u64 lifecycle_generation =
                slot_ptr->lifecycle_generation.load(astia::memory_order::acquire);

            pool_guard.release_lock();

            astia_rings* ring = nullptr;

            u64 signals = 0;
            u64 parked_generations[parked_operation_slots]{};

            {
                ring_guard guard(slot_ptr->lock);

                if (!slot_ptr->used || slot_ptr->owner.get() != owner ||
                    slot_ptr->state != ring_slot::lifecycle::active ||
                    slot_ptr->lifecycle_generation.load(astia::memory_order::acquire) !=
                        lifecycle_generation)
                    continue;

                ring    = rings_of(*slot_ptr);
                signals = ring::signal_mask(*slot_ptr);

                for (u32 p = 0; p < parked_operation_slots; ++p) {
                    const parked_op& op = slot_ptr->park[p];

                    if (op.used && op.type == parked_op::kind::operation && !op.done)
                        parked_generations[p] = op.generation;
                }
            }

            ring_slot& slot = *slot_ptr;

            while (signals != 0) {
                const u32 p = static_cast<u32>(__builtin_ctzll(signals));

                signals &= signals - 1;

                u64 generation = 0;

                {
                    ring_guard guard(slot.lock);

                    parked_op& op = slot.park[p];

                    if (slot.used && slot.owner.get() == owner &&
                        slot.state == ring_slot::lifecycle::active &&
                        slot.lifecycle_generation.load(astia::memory_order::acquire) ==
                            lifecycle_generation &&
                        rings_of(slot) == ring && op.used &&
                        op.type == parked_op::kind::operation &&
                        parked_generations[p] != 0 &&
                        op.generation == parked_generations[p] && !op.done &&
                        op.owner == parked_op::claim::none && !op.resuming &&
                        op.signal_interruptible) {
                        generation          = op.generation;
                        op.owner            = parked_op::claim::completion;
                        op.claim_generation = generation;
                    }
                }

                if (generation != 0)
                    dispatch::complete_control(owner, ring, slot.park[p], result,
                                               generation, parked_op::claim::completion);
            }

            cq_retrigger(slot);
        }
    }

    void io_poll_tick() {
        if (::astia::arch::timer_hz() == 0 || !ring::any_armed()) {
            astia::arch::arm_next_event(0);

            return;
        }

        const u64 now      = dispatch::poll_now_ns();
        u64       earliest = 0;
        u64       rings    = ring::armed_ring_bitmap();

        auto note = [&earliest](u64 deadline) {
            if (deadline != 0 && (earliest == 0 || deadline < earliest))
                earliest = deadline;
        };

        while (rings != 0) {
            const u32 index = static_cast<u32>(__builtin_ctzll(rings));

            rings &= rings - 1;

            ring_guard           pool_guard(ring_pool_lock());
            mm::shptr<ring_slot> slot_ptr = ring::slot_at(index);

            if (!slot_ptr || !slot_ptr->used)
                continue;

            ring_slot& slot = *slot_ptr;

            const u64 lifecycle_generation =
                slot.lifecycle_generation.load(astia::memory_order::acquire);

            pool_guard.release_lock();

            ring_guard ring_lock_guard(slot.lock);

            if (!slot.used || slot.state != ring_slot::lifecycle::active ||
                slot.lifecycle_generation.load(astia::memory_order::acquire) !=
                    lifecycle_generation)
                continue;

            u64 armed = ring::armed_mask(slot);
            if (armed == 0)
                continue;

            while (armed != 0) {
                const u32 p = static_cast<u32>(__builtin_ctzll(armed));

                armed &= armed - 1;

                parked_op& op = slot.park[p];

                if (!op.used || op.type != parked_op::kind::operation || op.done) {
                    ring::clear_armed(slot, p);

                    continue;
                }

                if (op.sleeping && now >= op.sleep_deadline)
                    op.sleep_ready = true;

                if (op.timed && now >= op.timeout_deadline) {
                    op.timed = false;

                    op.operation->request().timeout_expired(true);
                }

                if (op.poll_timed && now >= op.poll_deadline) {
                    op.poll_timed = false;

                    op.operation->request().poll_wakeup(true);
                }

                if (op.sleeping && !op.sleep_ready)
                    note(op.sleep_deadline);

                if (op.timed)
                    note(op.timeout_deadline);

                if (op.poll_timed)
                    note(op.poll_deadline);

                if (!op.sleeping && !op.timed && !op.poll_timed)
                    ring::clear_armed(slot, p);
            }
        }

        // Wake the timer at the earliest parked deadline, not just the tick.
        astia::arch::arm_next_event(earliest);

        ::astia::arch::cpu::request_local_reschedule();
    }

    void io_exec_process(proc::process* owner) {
        if (owner == nullptr)
            return;

        for (u32 i = 0; i < kernel_ring_slot_count; ++i) {
            ring_guard           pool_guard(ring_pool_lock());
            mm::shptr<ring_slot> slot = ring::slot_at(i);

            if (!slot || !slot->used || slot->owner.get() != owner)
                continue;

            const u64 lifecycle_generation =
                slot->lifecycle_generation.load(astia::memory_order::acquire);

            pool_guard.release_lock();

            bool deferred_reclaim = false;

            {
                ring_guard guard(slot->lock);

                if (!slot->used || slot->owner.get() != owner ||
                    slot->state != ring_slot::lifecycle::active ||
                    slot->lifecycle_generation.load(astia::memory_order::acquire) !=
                        lifecycle_generation)
                    continue;

                if (slot->sq_claimed || parked_claimed(*slot) ||
                    slot->detached_ops.load(astia::memory_order::acquire) != 0 ||
                    slot->continuation_ops.load(astia::memory_order::acquire) != 0) {
                    slot->detached_reclaim = true;
                    slot->state            = ring_slot::lifecycle::reclaiming;

                    slot->reclaiming.store(true, astia::memory_order::release);

                    slot->used = false;

                    detail::state().reclaim_pending.fetch_add(
                        1, astia::memory_order::release);

                    deferred_reclaim = true;
                }
                else {
                    slot->state = ring_slot::lifecycle::reclaiming;

                    slot->reclaiming.store(true, astia::memory_order::release);

                    slot->used = false;
                }
            }

            if (deferred_reclaim) {
                (void) runner::reclaim_pending(*slot, rings_of(*slot));
                continue;
            }

            parked_cleanup cleanup{};

            {
                ring_guard guard(slot->lock);

                reap_completed(*slot, cleanup);
            }

            unmap_ring_user(*slot, owner);
            clear_slot(*slot, cleanup);
            cleanup.release();

            ring_guard pool_flip(ring_pool_lock());

            slot->reclaiming.store(false, astia::memory_order::release);

            ring::retire(slot->pool_index);
        }

        ready_files().prune();
    }

    void io_exit_process(proc::process* owner) {
        if (owner == nullptr)
            return;

        for (u32 i = 0; i < kernel_ring_slot_count; ++i) {
            ring_guard           pool_guard(ring_pool_lock());
            mm::shptr<ring_slot> slot = ring::slot_at(i);

            if (!slot || !slot->used || slot->owner.get() != owner)
                continue;

            const u64 lifecycle_generation =
                slot->lifecycle_generation.load(astia::memory_order::acquire);

            pool_guard.release_lock();

            // No detached operation may outlive its process: a driver that
            // never resumed is completed with -ECANCELED now, so the slot is
            // torn down below instead of waiting forever (#1143).
            {
                ring_guard guard(slot->lock);

                if (!slot->used || slot->owner.get() != owner ||
                    slot->state != ring_slot::lifecycle::active ||
                    slot->lifecycle_generation.load(astia::memory_order::acquire) !=
                        lifecycle_generation)
                    continue;

                slot->state = ring_slot::lifecycle::reclaiming;

                slot->reclaiming.store(true, astia::memory_order::release);

                slot->used = false;
            }

            (void) runner::reclaim_pending(*slot, rings_of(*slot));

            {
                ring_guard guard(slot->lock);

                if (slot->sq_claimed || parked_claimed(*slot) ||
                    slot->detached_ops.load(astia::memory_order::acquire) != 0 ||
                    slot->continuation_ops.load(astia::memory_order::acquire) != 0) {
                    slot->detached_reclaim = true;

                    detail::state().reclaim_pending.fetch_add(
                        1, astia::memory_order::release);
                    continue;
                }
            }

            parked_cleanup cleanup{};

            {
                ring_guard guard(slot->lock);

                reap_completed(*slot, cleanup);
            }

            // No operation may outlive its process.  In particular, a parked
            // pipe read holds an open_file reference; leaving the ring slot
            // behind until waitpid would keep that endpoint alive and prevent
            // EOF from reaching the other end.  The process is gone, so cancel
            // all parked operations while the slot is still owned by it.
            unmap_ring_user(*slot, owner);
            clear_slot(*slot, cleanup);
            cleanup.release();

            {
                ring_guard pool_flip(ring_pool_lock());

                slot->reclaiming.store(false, astia::memory_order::release);

                ring::retire(slot->pool_index);
            }
        }

        ready_files().prune();
    }
} // namespace astia::io::aio
