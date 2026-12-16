#include "aio.hpp"

#include <astia/api/errno.h>
#include <astia/arch/cpu.hpp>
#include <astia/arch/spinlock_guard.hpp>
#include <astia/arch/timer.hpp>
#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>

#include "dispatch.hpp"
#include "memory.hpp"
#include "ready_list.hpp"
#include "ring.hpp"

namespace astia::io::aio {
    namespace {
        user_memory_adapter g_user_memory{};
        ready_list          g_ready_files;

        void note_ready_file(const io_device* dev) {
            if (dev == nullptr)
                return;

            const auto device = dev->self_reference();

            if (!device || device->pending().empty())
                return;

            g_ready_files.note(device);
        }

        void service_ready_files() {
            // A queue that still has parked work is re-noted by service():
            // poll-driven backends make progress only when submit() runs
            // again on the next task tick.
            g_ready_files.service();
        }
    }

    void set_user_memory_adapter(const user_memory_adapter& adapter) {
        g_user_memory = adapter;
    }

    const user_memory_adapter& user_memory() {
        return g_user_memory;
    }

    void prune_deferred_ready() {
        g_ready_files.prune();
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

        ring_guard           pool_guard(g_ring_pool_lock);
        mm::shptr<ring_slot> slot = slot_of(ring);

        if (!slot || !ring_layout_ok(*slot, ring))
            return -EINVAL;

        ring_guard ring_lock_guard(slot->lock);

        // The ring lock pins the slot while the submitter runs.  The pool is
        // needed only for lookup/lifetime, not for dispatch or CQ work.
        pool_guard.release_lock();

        const ring_layout& layout = slot->layout;

        u8* const base = slot->map;

        if (!layout.sq_cursors_ok(base))
            return -EINVAL;

        dispatch::retry_pending(*slot, rings_of(*slot));

        astia_sq_ring* sq = layout.sq(base);

        const u32 tail = astia::atomic_ref(sq->tail).load(astia::memory_order::acquire);
        u32       head = astia::atomic_ref(sq->head).load(astia::memory_order::relaxed);
        u32       consumed = 0;

        if (tail - head > layout.sq_entries)
            return -EINVAL;

        while (consumed < to_submit && head != tail) {
            const astia_sqe s = *layout.sqe(base, head);

            if (!dispatch::dispatch_one(*slot, ring, s))
                break;

            head += 1;

            astia::atomic_ref(sq->head).store(head, astia::memory_order::release);

            consumed += 1;
        }

        // Inline completions and pin failures use park storage so their
        // resource release is deferred just like an IRQ completion.  Detach
        // them while protected, then release after unlocking below.
        // This single cleanup generation also reclaims completions left by a
        // previous enter.  Keeping an earlier generation alive on this small
        // kernel stack would both overwrite resources when slots are reused
        // and exceed the 16 KiB stack budget.
        parked_cleanup& cleanup = slot->cleanup;

        // No parked operation anywhere means the 64-slot detach walk has
        // nothing to release.
        if (ring::parked_total.load(astia::memory_order::acquire) != 0)
            reap_completed(*slot, cleanup);

        cq_retrigger(*slot);

        ring_lock_guard.unlock();
        cleanup.release();

        return static_cast<long>(consumed);
    }

    bool io_allow_kernel_buffers(astia_rings* ring) {
        ring_guard           pool_guard(g_ring_pool_lock);
        mm::shptr<ring_slot> slot = slot_of(ring);

        if (!slot || slot->owner.get() != proc::current_process())
            return false;

        ring_guard ring_lock_guard(slot->lock);

        pool_guard.release_lock();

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

        bool indexed[kernel_ring_slot_count][parked_operation_slots]{};

        snapshot_waiters(dev, indexed);

        bool marked = false;

        for (u32 i = 0; i < kernel_ring_slot_count; ++i) {
            for (u32 p = 0; p < parked_operation_slots; ++p) {
                if (!indexed[i][p])
                    continue;

                ring_guard           pool_guard(g_ring_pool_lock);
                mm::shptr<ring_slot> slot_ptr = ring::slot_at(i);

                if (!slot_ptr || !slot_ptr->used)
                    continue;

                ring_slot& slot = *slot_ptr;

                ring_guard ring_lock_guard(slot.lock);

                pool_guard.release_lock();

                parked_op& op = slot.park[p];

                if (op.used && op.type == parked_op::kind::operation && !op.done &&
                    op.handle && op.handle->parent().get() == dev &&
                    op.operation->request().user_data() != excluded_user_data) {
                    op.device_ready = true;
                    marked          = true;
                }
            }
        }

        if (marked)
            ring::note_scan_pending();

        note_ready_file(dev);

        if (::astia::arch::cpu::in_interrupt())
            ::astia::arch::cpu::request_local_reschedule();
    }

    namespace {
        /// A process that exited with detached operations left the ring in
        /// place until they finish.  Once the last one publishes, tear the
        /// slot down from task context.
        void reclaim_detached_slots() {
            for (u32 i = 0; i < kernel_ring_slot_count; ++i) {
                ring_guard           pool_guard(g_ring_pool_lock);
                mm::shptr<ring_slot> slot = ring::slot_at(i);

                if (!slot || !slot->used || !slot->detached_reclaim)
                    continue;

                ring_guard ring_lock_guard(slot->lock);

                pool_guard.release_lock();

                if (slot->detached_ops.load(astia::memory_order::acquire) != 0)
                    continue;

                slot->reclaiming.store(true, astia::memory_order::release);

                parked_cleanup& cleanup = slot->cleanup;

                reap_completed(*slot, cleanup);
                unmap_ring_user(*slot, slot->owner.get());
                clear_slot(*slot, cleanup);
                ring_lock_guard.unlock();
                cleanup.release();

                {
                    ring_guard pool_flip(g_ring_pool_lock);

                    slot->used = false;

                    slot->reclaiming.store(false, astia::memory_order::release);

                    ring::retire(slot->pool_index);
                }
            }
        }
    } // namespace

    void io_process_deferred_ready() {
        // Discovery is lock-free: the counters are nonzero only while some
        // ring has work the scans could act on, so an idle submit touches no
        // ring-pool lock at all.
        if (ring::reclaim_pending.load(astia::memory_order::acquire) != 0)
            reclaim_detached_slots();

        service_ready_files();

        if (!ring::take_scan_pending())
            return;

        u64 rings = ring::parked_ring_bitmap();

        while (rings != 0) {
            const u32 i = static_cast<u32>(__builtin_ctzll(rings));

            rings &= rings - 1;

            // One pool lookup per ring, not per parked slot: taking the global
            // pool lock for every (ring, slot) pair made an empty submit walk
            // every ring slot before doing any work.
            ring_guard           pool_guard(g_ring_pool_lock);
            mm::shptr<ring_slot> slot_ptr = ring::slot_at(i);

            if (!slot_ptr || !slot_ptr->used || !slot_ptr->owner)
                continue;

            ring_slot& slot = *slot_ptr;

            ring_guard ring_lock_guard(slot.lock);

            pool_guard.release_lock();

            for (u32 p = 0; p < parked_operation_slots; ++p) {
                parked_op& op = slot.park[p];

                proc::process* owner = slot.owner.get();

                if (op.used && op.type == parked_op::kind::operation && !op.done &&
                    (op.device_ready || op.sleep_ready ||
                     op.operation->request().timeout_expired() ||
                     op.operation->request().poll_wakeup())) {
                    op.device_ready = false;

                    if (op.sleep_ready) {
                        op.sleep_ready = false;

                        dispatch::complete_control(owner, rings_of(slot), op, 0);
                    }
                    else {
                        dispatch::resume_parked(owner, rings_of(slot), op, &slot);
                    }
                }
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
            ring_guard           pool_guard(g_ring_pool_lock);
            mm::shptr<ring_slot> slot_ptr = ring::slot_at(indices[j]);

            if (!slot_ptr || !slot_ptr->used || slot_ptr->owner.get() != owner)
                continue;

            ring_slot& slot = *slot_ptr;

            ring_guard ring_lock_guard(slot.lock);

            pool_guard.release_lock();

            astia_rings* ring = rings_of(slot);

            u64 signals = ring::signal_mask(slot);

            while (signals != 0) {
                const u32 p = static_cast<u32>(__builtin_ctzll(signals));

                signals &= signals - 1;

                parked_op& op = slot.park[p];

                if (op.used && op.type == parked_op::kind::operation && !op.done &&
                    op.signal_interruptible)
                    dispatch::complete_control(owner, ring, op, result);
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

            ring_guard           pool_guard(g_ring_pool_lock);
            mm::shptr<ring_slot> slot_ptr = ring::slot_at(index);

            if (!slot_ptr || !slot_ptr->used)
                continue;

            ring_slot& slot = *slot_ptr;

            u64 armed = ring::armed_mask(slot);

            if (armed == 0)
                continue;

            ring_guard ring_lock_guard(slot.lock);

            pool_guard.release_lock();

            while (armed != 0) {
                const u32 p = static_cast<u32>(__builtin_ctzll(armed));

                armed &= armed - 1;

                parked_op& op = slot.park[p];

                if (!op.used || op.type != parked_op::kind::operation || op.done) {
                    ring::clear_armed(slot, p);

                    continue;
                }

                bool marked = false;

                if (op.sleeping && now >= op.sleep_deadline) {
                    op.sleep_ready = true;
                    marked         = true;
                }

                if (op.timed && now >= op.timeout_deadline) {
                    op.timed = false;
                    marked   = true;

                    op.operation->request().timeout_expired(true);
                }

                if (op.poll_timed && now >= op.poll_deadline) {
                    op.poll_timed = false;
                    marked        = true;

                    op.operation->request().poll_wakeup(true);
                }

                if (marked)
                    ring::note_scan_pending();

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
            ring_guard           pool_guard(g_ring_pool_lock);
            mm::shptr<ring_slot> slot = ring::slot_at(i);

            if (!slot || !slot->used || slot->owner.get() != owner)
                continue;

            ring_guard ring_lock_guard(slot->lock);

            pool_guard.release_lock();

            if (slot->detached_ops.load(astia::memory_order::acquire) != 0) {
                if (!slot->detached_reclaim) {
                    slot->detached_reclaim = true;

                    ring::reclaim_pending.fetch_add(1, astia::memory_order::release);
                }

                continue;
            }

            slot->reclaiming.store(true, astia::memory_order::release);

            parked_cleanup& cleanup = slot->cleanup;

            reap_completed(*slot, cleanup);
            unmap_ring_user(*slot, owner);
            clear_slot(*slot, cleanup);
            ring_lock_guard.unlock();
            cleanup.release();

            ring_guard pool_flip(g_ring_pool_lock);

            slot->used = false;

            slot->reclaiming.store(false, astia::memory_order::release);

            ring::retire(slot->pool_index);
        }

        g_ready_files.prune();
    }

    void io_exit_process(proc::process* owner) {
        if (owner == nullptr)
            return;

        for (u32 i = 0; i < kernel_ring_slot_count; ++i) {
            ring_guard           pool_guard(g_ring_pool_lock);
            mm::shptr<ring_slot> slot = ring::slot_at(i);

            if (!slot || !slot->used || slot->owner.get() != owner)
                continue;

            ring_guard ring_lock_guard(slot->lock);

            pool_guard.release_lock();

            if (slot->detached_ops.load(astia::memory_order::acquire) != 0) {
                if (!slot->detached_reclaim) {
                    slot->detached_reclaim = true;

                    ring::reclaim_pending.fetch_add(1, astia::memory_order::release);
                }

                continue;
            }

            slot->reclaiming.store(true, astia::memory_order::release);

            parked_cleanup& cleanup = slot->cleanup;

            reap_completed(*slot, cleanup);
            // No operation may outlive its process.  In particular, a parked
            // pipe read holds an open_file reference; leaving the ring slot
            // behind until waitpid would keep that endpoint alive and prevent
            // EOF from reaching the other end.  The process is gone, so cancel
            // all parked operations while the slot is still owned by it.
            unmap_ring_user(*slot, owner);
            clear_slot(*slot, cleanup);
            ring_lock_guard.unlock();
            cleanup.release();

            {
                ring_guard pool_flip(g_ring_pool_lock);

                slot->used = false;

                slot->reclaiming.store(false, astia::memory_order::release);

                ring::retire(slot->pool_index);
            }
        }

        g_ready_files.prune();
    }
} // namespace astia::io::aio
