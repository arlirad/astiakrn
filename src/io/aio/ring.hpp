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

namespace astia::io::aio::runner {
    struct detached_state;
}

namespace astia::io::aio::ring {
    /// Global discovery counters for the deferred-ready scan: a nonzero value
    /// means some ring may need servicing, so the common idle submit skips the
    /// ring-pool walk (and its locks) entirely.
    inline astia::atomic<u32> parked_total{0};
    inline astia::atomic<u32> reclaim_pending{0};

    inline constexpr u32 slot_count = resource_limits::queue::aio_ring_slots;
    inline constexpr u32 parked_slot_count =
        resource_limits::queue::aio_parked_operations;
    inline constexpr u32 kernel_ring_slot_count = slot_count;
    inline constexpr u32 parked_operation_slots = parked_slot_count;
    inline constexpr usz mapping_bytes =
        sizeof(astia_rings) + sizeof(astia_sq_ring) + sizeof(astia_cq_ring) +
        sizeof(astia_sqe) * kernel_ring_max_entries +
        sizeof(astia_cqe) * (2 * kernel_ring_max_entries);
    inline constexpr usz mapping_pages =
        align_up(mapping_bytes, mm::page_size) / mm::page_size;
    inline constexpr u32 user_mapping_pages = static_cast<u32>(mapping_pages);

    struct ring_lock {
        core::spinlock       lock;
        static constexpr u32 cpu_slots = arch::platform::max_cpu_count;
        u32                  depth[cpu_slots]{};

        void acquire();
        void release();
    };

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

    struct parked_op {
        enum class kind : u8 {
            operation,
            oom_completion,
        };

        bool                     used;
        kind                     type                 = kind::operation;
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

        void clear() {
            if (operation != nullptr)
                operation->release_owner();

            operation            = nullptr;
            used                 = false;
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
        }
    };

    struct parked_cleanup {
        mm::shptr<fs::open_file> handles[parked_slot_count];
        /// Parked slots detached since the last release, so an empty batch
        /// does not walk the whole table.
        u32 pending = 0;

        void release();
    };

    struct ring_slot {
        ring_lock                lock;
        bool                     used;
        mm::shptr<proc::process> owner;
        u64                      user_base;
        ring_layout              layout;
        u32                      waiters;
        atomic<u32>              detached_ops;
        runner::detached_state*  detached_head;

        struct pending_detached_cqe {
            u64  user_data;
            i32  result;
            bool used;
            bool ready;
        };

        pending_detached_cqe pending_detached[aio::kernel_ring_max_entries];
        bool                 detached_reclaim;
        atomic<bool>         reclaiming;
        bool                 notify_pending;
        u32                  notify_signaled;
        u32                  pool_index;
        /// Next ring owned by the same process; guarded by the owner lock.
        ring_slot*  next_owner = nullptr;
        bool        kernel_buffers;
        atomic<u64> armed_mask;
        atomic<u64> signal_mask;
        /// Parked operations on this ring; guarded by `lock`.  The global
        /// parked bitmap mirrors whether it is nonzero.
        u32            parked_ops;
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

            slot.pending_detached[i] = {user_data, 0, true, false};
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
    extern ring_lock     g_ring_pool_lock;

    /// Rings with parked operations are tracked as a global bitmap so the
    /// deferred-ready scan visits only rings that can hold parked work
    /// instead of walking every slot on each scheduler yield.
    inline atomic<u64> g_parked_ring_bitmap{0};

    inline u64 parked_ring_bitmap() {
        return g_parked_ring_bitmap.load(memory_order::acquire);
    }

    /// Set when a parked operation may have become runnable (device readiness
    /// or an armed deadline fired).  The deferred-ready scan runs once per
    /// set instead of on every scheduler yield; a mark that lands during a
    /// scan simply schedules one more.
    inline atomic<bool> g_scan_pending{false};

    inline void note_scan_pending() {
        g_scan_pending.store(true, memory_order::release);
    }

    inline bool take_scan_pending() {
        return g_scan_pending.exchange(false, memory_order::acq_rel);
    }

    astia_rings*         rings_of(const ring_slot& slot);
    mm::shptr<ring_slot> slot_of(const astia_rings* ring);
    bool                 ring_layout_ok(const ring_slot& slot, const astia_rings* ring);

    long map_ring_for_user(ring_slot& slot, u32 index, proc::process* owner, u64* out);
    void unmap_ring_user(ring_slot& slot, proc::process* owner);

    /// Claim a parked-operation slot on `slot` and account it globally, so
    /// the deferred-ready scan can skip rings with nothing parked.  Returns
    /// nullptr when every slot is in flight.  Caller holds the ring lock.
    inline parked_op* acquire_park_slot(ring_slot& slot) {
        for (u32 i = 0; i < parked_slot_count; ++i) {
            if (slot.park[i].used)
                continue;

            slot.park[i].used = true;

            parked_total.fetch_add(1, memory_order::release);

            if (slot.parked_ops++ == 0)
                g_parked_ring_bitmap.fetch_or(u64{1} << slot.pool_index,
                                              memory_order::acq_rel);

            return &slot.park[i];
        }

        return nullptr;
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
    bool cq_has_capacity(const ring_slot& slot, const astia_rings* ring, u32 count);
    void cq_retrigger(ring_slot& slot);

    u64  ready_generation();
    void note_device_ready(const fs::file* device);

    /// Parked deadlines are tracked as a per-ring bitmask so the timer tick
    /// can skip rings with no armed sleep/timeout/poll operation.  The global
    /// bitmap makes the idle tick O(1).
    inline atomic<u64> g_armed_ring_bitmap{0};

    inline bool any_armed() {
        return g_armed_ring_bitmap.load(memory_order::acquire) != 0;
    }

    inline u64 armed_ring_bitmap() {
        return g_armed_ring_bitmap.load(memory_order::acquire);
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
            g_armed_ring_bitmap.fetch_or(u64{1} << slot.pool_index,
                                         memory_order::acq_rel);
    }

    inline void clear_armed(ring_slot& slot, u32 park_index) {
        if (park_index >= parked_slot_count)
            return;

        const u64 bit      = u64{1} << park_index;
        const u64 previous = slot.armed_mask.fetch_and(~bit, memory_order::acq_rel);

        if (previous == bit)
            g_armed_ring_bitmap.fetch_and(~(u64{1} << slot.pool_index),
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
    void snapshot_waiters(const fs::file* key,
                          bool (&indexed)[slot_count][parked_slot_count]);

    /// Drop a cleared ring from the registry and release its id; the
    /// slot is freed once its last reference goes.  Caller holds the pool lock.
    void retire(u32 index);

    long setup(u32 entries, u32 flags, astia_rings** out);
    long destroy(astia_rings* ring);
} // namespace astia::io::aio::ring
