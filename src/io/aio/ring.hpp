#pragma once

#include <astia/arch/cpu.hpp>
#include <astia/arch/interrupts.hpp>
#include <astia/arch/platform.hpp>
#include <astia/atomic.hpp>
#include <astia/core/cancellation.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/io.hpp>
#include <astia/memory.hpp>
#include <astia/mm/iovec.hpp>
#include <astia/mm/share.hpp>
#include <astia/mm/uptr.hpp>

#include "../../proc/proc.hpp"
#include "aio.hpp"
#include "memory.hpp"
#include "ring_layout.hpp"
#include "state.hpp"

namespace astia::io::aio::runner {
    struct detached_state;
}

namespace astia::io::aio::ring {
    class ring_guard {
        public:
        explicit ring_guard(ring_lock& lock);
        ~ring_guard();

        ring_guard(const ring_guard&)            = delete;
        ring_guard& operator=(const ring_guard&) = delete;

        void unlock();
        void release_lock();

        private:
        arch::interrupt_guard _gate;
        ring_lock&            _lock;
        bool                  _held = true;
    };

    struct ring_slot;

    struct parked_op {
        enum class kind : u8 {
            operation,
            oom_completion,
        };

        bool used;

        enum class claim : u8 {
            none,
            completion,
            resume,
            cancellation,
            reclaim,
        };

        kind                     type                 = kind::operation;
        claim                    owner                = claim::none;
        u64                      generation           = 0;
        u64                      claim_generation     = 0;
        bool                     done                 = false;
        bool                     resuming             = false;
        bool                     control              = false;
        bool                     signal_interruptible = false;
        bool                     readiness            = false;
        bool                     sleeping             = false;
        bool                     timed                = false;
        bool                     poll_timed           = false;
        bool                     sleep_absolute       = false;
        bool                     sleep_ready          = false;
        bool                     device_ready         = false;
        u32                      poll_events          = 0;
        u64                      sleep_deadline       = 0;
        u64                      timeout_deadline     = 0;
        u64                      poll_deadline        = 0;
        u64                      sleep_remaining_user = 0;
        bool                     pending_cqe          = false;
        u64                      pending_user_data    = 0;
        i32                      pending_result       = 0;
        i32                      fd;
        mm::shptr<fs::open_file> handle;
        ::astia::io::operation*  operation = nullptr;
        core::cltoken            token{};
        ring_slot*               slot = nullptr;

        void clear() {
            operation            = nullptr;
            used                 = false;
            owner                = claim::none;
            generation           = 0;
            claim_generation     = 0;
            type                 = kind::operation;
            done                 = false;
            resuming             = false;
            control              = false;
            signal_interruptible = false;
            readiness            = false;
            sleeping             = false;
            timed                = false;
            poll_timed           = false;
            sleep_absolute       = false;
            sleep_ready          = false;
            device_ready         = false;
            poll_events          = 0;
            sleep_deadline       = 0;
            timeout_deadline     = 0;
            poll_deadline        = 0;
            sleep_remaining_user = 0;
            pending_cqe          = false;
            pending_user_data    = 0;
            pending_result       = 0;
            fd                   = 0;
            handle               = {};
            token                = {};
            slot                 = nullptr;
        }
    };

    struct parked_cleanup {
        mm::shptr<fs::open_file> handles[parked_slot_count];
        ::astia::io::operation*  operations[parked_slot_count]{};
        /// Parked slots detached since the last release, so an empty batch
        /// does not walk the whole table.
        u32 pending = 0;
        /// Waiter-index numbers detached since the last release.  Removal
        /// takes a waiter bucket lock, so detach only records the numbers
        /// here and release() unlinks them after the ring lock is dropped.
        u16 waiter_numbers[parked_slot_count]{};
        u32 waiter_count = 0;

        void release();
    };

    struct ring_slot {
        ring_lock lock;
        ring_lock cq_lock;
        bool      used;

        enum class lifecycle : u8 {
            free,
            active,
            reclaiming,
        };

        lifecycle                state      = lifecycle::free;
        u64                      generation = 0;
        atomic<u64>              lifecycle_generation{0};
        u64                      operation_generation = 0;
        bool                     sq_claimed           = false;
        u64                      sq_claim_generation  = 0;
        u32                      sq_claim_head        = 0;
        mm::shptr<proc::process> owner;
        u64                      user_base;
        ring_layout              layout;
        u32                      waiters;
        atomic<u32>              detached_ops;
        atomic<u32>              continuation_ops;
        runner::detached_state*  detached_head;

        struct pending_detached_cqe {
            u64  user_data;
            i32  result;
            bool used;
            bool ready;
            bool publishing = false;
            u64  generation = 0;
        };

        pending_detached_cqe pending_detached[aio::kernel_ring_max_entries];
        bool                 detached_reclaim;
        bool                 reclaim_in_progress;
        u32                  cq_reserved;
        atomic<bool>         reclaiming;
        bool                 notify_pending;
        u32                  notify_signaled;
        /// CQ tail covered by the last notification: the same pending CQE is
        /// never signalled twice (astiakrn#1084).
        u32 notify_tail;
        u32 pool_index;
        /// Next ring owned by the same process; guarded by the owner lock.
        ring_slot* next_owner = nullptr;
        bool       kernel_buffers;
        alignas(8) atomic<u64> armed_mask;
        alignas(8) atomic<u64> signal_mask;
        alignas(8) atomic<u64> parked_mask;
        parked_op      park[parked_slot_count];
        parked_cleanup cleanup;
        alignas(mm::page_size) u8 map[mapping_pages * mm::page_size];
    };

    /// A dispatched detached operation owns one pending_detached entry from
    /// launch until its completion is published.  The entry is reserved
    /// (used and not ready) before the operation body runs, so an operation
    /// that has already executed can never lose its completion to a full CQ.
    /// An exhausted table refuses to run the SQE and completes it with
    /// -EBUSY when the CQ has room; a completely full CQ leaves the SQE
    /// queued instead of replaying it.  `ready` entries are completions
    /// waiting for CQ space.
    inline bool reserve_detached_cqe(ring_slot& slot, u64 user_data, u32& index) {
        for (u32 i = 0; i < aio::kernel_ring_max_entries; ++i) {
            if (slot.pending_detached[i].used)
                continue;

            slot.pending_detached[i] = {user_data, 0,     true,
                                        false,     false, ++slot.operation_generation};
            index                    = i;

            return true;
        }

        return false;
    }

    inline void publish_detached_cqe(ring_slot& slot, u32 index, i32 result) {
        if (index >= aio::kernel_ring_max_entries)
            return;

        slot.pending_detached[index].result = result;
        slot.pending_detached[index].ready  = true;
    }

    inline void release_detached_cqe(ring_slot& slot, u32 index) {
        if (index < aio::kernel_ring_max_entries)
            slot.pending_detached[index] = {};
    }

    /// The ring registered under `index`, or nullptr.  Readers walk the
    /// RCU registry, so the lookup is lock-free.
    mm::shptr<ring_slot> slot_at(u32 index);
    mm::shptr<ring_slot> retain_slot(ring_slot& slot);
    ring_lock&           ring_pool_lock();

    astia_rings*         rings_of(const ring_slot& slot);
    mm::shptr<ring_slot> slot_of(const astia_rings* ring);
    bool                 ring_handle_ok(const ring_slot& slot, const astia_rings* ring);
    bool                 ring_layout_ok(const ring_slot& slot, const astia_rings* ring);

    long map_ring_for_user(ring_slot& slot, u32 index, proc::process* owner, u64* out);
    void unmap_ring_user(ring_slot& slot, proc::process* owner);

    inline void note_parked(ring_slot& slot, u32 park_index);
    inline void clear_parked(ring_slot& slot, u32 park_index);

    /// Claim a parked-operation slot on `slot` and account it globally, so
    /// the deferred-ready scan can skip rings with nothing parked.  Returns
    /// nullptr when every slot is in flight.  Caller holds the ring lock.
    inline parked_op* acquire_park_slot(ring_slot& slot) {
        for (u32 i = 0; i < parked_slot_count; ++i) {
            if (slot.park[i].used)
                continue;

            slot.park[i].used       = true;
            slot.park[i].generation = ++slot.operation_generation;
            slot.park[i].owner      = parked_op::claim::none;
            slot.park[i].slot       = &slot;

            note_parked(slot, i);
            detail::state().parked_total.fetch_add(1, memory_order::release);

            return &slot.park[i];
        }

        return nullptr;
    }

    inline void release_park_slot(ring_slot& slot, parked_op& op) {
        if (!op.used)
            return;

        const auto offset = static_cast<usz>(&op - slot.park);
        if (offset < parked_slot_count)
            clear_parked(slot, static_cast<u32>(offset));

        op.clear();
        detail::state().parked_total.fetch_sub(1, memory_order::release);
    }

    void detach_parked(ring_slot& slot, parked_cleanup& cleanup,
                       bool completed_only = false);
    void clear_slot(ring_slot& slot, parked_cleanup& cleanup);
    void reap_completed(ring_slot& slot, parked_cleanup& cleanup);

    /// Post through a known slot.  Completion paths that already hold the
    /// ring slot (the async runner) must use this overload: the ring pointer
    /// they carry is a user virtual address, and cq_post() can only resolve
    /// that through the current process, while a ready-queue poll may run in
    /// another process's context.
    bool cq_post(ring_slot& slot, u64 user_data, i32 result);
    bool cq_post(astia_rings* ring, u64 user_data, i32 result);
    bool cq_post_guarded(astia_rings* ring, u64 user_data, i32 result);

    struct cq_reservation {
        ring_slot*   slot      = nullptr;
        astia_rings* ring      = nullptr;
        u32          remaining = 0;
    };

    bool cq_reserve(ring_slot& slot, const astia_rings* ring, u32 count,
                    cq_reservation& reservation);
    bool cq_post_reserved(cq_reservation& reservation, u64 user_data, i32 result);
    void cq_release(cq_reservation& reservation);
    bool cq_has_capacity(const ring_slot& slot, const astia_rings* ring, u32 count);
    void cq_retrigger(ring_slot& slot);

    u32  ready_generation();
    void note_device_ready(const fs::file* device);

    /// Parked deadlines are tracked as a per-ring bitmask so the timer tick
    /// can skip rings with no armed sleep/timeout/poll operation.  The global
    /// bitmap makes the idle tick O(1).
    inline bool any_armed() {
        return detail::state().armed_ring_bitmap.load(memory_order::acquire) != 0;
    }

    inline u64 armed_ring_bitmap() {
        return detail::state().armed_ring_bitmap.load(memory_order::acquire);
    }

    inline u64 armed_mask(const ring_slot& slot) {
        return const_cast<ring_slot&>(slot).armed_mask.load(memory_order::acquire);
    }

    inline void note_armed(ring_slot& slot, u32 park_index) {
        if (park_index >= parked_slot_count)
            return;

        const u64 bit      = u64{1} << park_index;
        const u64 previous = slot.armed_mask.fetch_or(bit, memory_order::acq_rel);

        if (previous == 0)
            detail::state().armed_ring_bitmap.fetch_or(u64{1} << slot.pool_index,
                                                       memory_order::acq_rel);
    }

    inline void clear_armed(ring_slot& slot, u32 park_index) {
        if (park_index >= parked_slot_count)
            return;

        const u64 bit      = u64{1} << park_index;
        const u64 previous = slot.armed_mask.fetch_and(~bit, memory_order::acq_rel);

        if (previous == bit)
            detail::state().armed_ring_bitmap.fetch_and(~(u64{1} << slot.pool_index),
                                                        memory_order::acq_rel);
    }

    /// Rings with at least one occupied park slot.  The deferred-ready scan
    /// uses this mask so an idle submit skips unused rings instead of walking
    /// every registry slot on each wakeup.
    inline u64 parked_ring_bitmap() {
        return detail::state().parked_ring_bitmap.load(memory_order::acquire);
    }

    inline u64 parked_mask(const ring_slot& slot) {
        return const_cast<ring_slot&>(slot).parked_mask.load(memory_order::acquire);
    }

    inline void note_parked(ring_slot& slot, u32 park_index) {
        if (park_index >= parked_slot_count)
            return;

        const u64 previous =
            slot.parked_mask.fetch_or(u64{1} << park_index, memory_order::acq_rel);

        if (previous == 0)
            detail::state().parked_ring_bitmap.fetch_or(u64{1} << slot.pool_index,
                                                        memory_order::acq_rel);
    }

    inline void clear_parked(ring_slot& slot, u32 park_index) {
        if (park_index >= parked_slot_count)
            return;

        const u64 bit      = u64{1} << park_index;
        const u64 previous = slot.parked_mask.fetch_and(~bit, memory_order::acq_rel);

        if (previous == bit)
            detail::state().parked_ring_bitmap.fetch_and(~(u64{1} << slot.pool_index),
                                                         memory_order::acq_rel);
    }

    inline void clear_all_parked(ring_slot& slot) {
        if (slot.parked_mask.exchange(0, memory_order::acq_rel) != 0)
            detail::state().parked_ring_bitmap.fetch_and(~(u64{1} << slot.pool_index),
                                                         memory_order::acq_rel);
    }

    void clear_all_armed(ring_slot& slot);

    inline u64 signal_mask(const ring_slot& slot) {
        return const_cast<ring_slot&>(slot).signal_mask.load(memory_order::acquire);
    }

    inline void note_signalable(ring_slot& slot, u32 park_index) {
        if (park_index < parked_slot_count)
            slot.signal_mask.fetch_or(u64{1} << park_index, memory_order::acq_rel);
    }

    inline void clear_signalable(ring_slot& slot, u32 park_index) {
        if (park_index < parked_slot_count)
            slot.signal_mask.fetch_and(~(u64{1} << park_index), memory_order::acq_rel);
    }

    inline void clear_all_signalable(ring_slot& slot) {
        slot.signal_mask.store(0, memory_order::release);
    }

    /// Snapshot the ring indices owned by one process for signal delivery.
    u32  owner_ring_indices(proc::process* owner, u8* out, u32 capacity);
    void clear_waiter_hint(const ring_slot& slot, u32 park_index);
    void publish_waiter_hint(const ring_slot& slot, u32 park_index, const fs::file* key);

    /// Drop a cleared ring from the registry and release its id; the
    /// slot is freed once its last reference goes.  Caller holds the pool lock.
    void retire(u32 index);

    long setup(u32 entries, u32 flags, astia_rings** out);
    long destroy(astia_rings* ring);
} // namespace astia::io::aio::ring
