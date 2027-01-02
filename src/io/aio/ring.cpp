#include "ring.hpp"

#include <astia/api/errno.h>
#include <astia/atomic.hpp>
#include <astia/memory.hpp>
#include <astia/proc/user_layout.hpp>
#include <astia/rcu/tree.hpp>

#include "../../ipc/futex.hpp"
#include "runner.hpp"

#include <cstddef>
#include <new>

extern "C" void astia_readiness_notify() __attribute__((weak));

namespace astia::io::aio::ring {
    static_assert(alignof(ring_slot) >= mm::page_size);
    static_assert(mapping_bytes <= sizeof(ring_slot::map));
    static_assert(slot_count <= 64, "ring ids index 64-bit bitmaps");

    ring_lock& ring_pool_lock() {
        return detail::state().ring_pool_lock;
    }

    namespace {
        using ring_tree = rcu::tree<u32, mm::shptr<ring_slot>>;

        /// Ring registry: id -> slot.  Ids are the index into the per-ring
        /// bitmaps, so a slot keeps its id for the rest of the boot and is
        /// reused once it is free.  The tree gives lock-free readers.
        ring_tree& ring_registry() {
            return detail::state().ring_registry;
        }

        u32 waiter_index_hash(const fs::file* key) {
            return (static_cast<u32>(reinterpret_cast<u64>(key) >> 4) &
                    (waiter_index_buckets - 1));
        }

        u32 waiter_index_number(u32 slot, u32 park_index) {
            return slot * parked_slot_count + park_index;
        }

        void add_owner_ring(ring_slot& slot) {
            if (!slot.owner)
                return;

            arch::interrupt_spinlock_guard guard(detail::state().owner_lock);

            ring_slot* head = static_cast<ring_slot*>(slot.owner->aio_ring_head());

            for (ring_slot* entry = head; entry != nullptr; entry = entry->next_owner) {
                if (entry == &slot)
                    return;
            }

            slot.next_owner = head;

            slot.owner->set_aio_ring_head(&slot);
        }

        void remove_owner_ring(ring_slot& slot, proc::process* owner) {
            if (owner == nullptr)
                return;

            arch::interrupt_spinlock_guard guard(detail::state().owner_lock);

            ring_slot* head = static_cast<ring_slot*>(owner->aio_ring_head());

            if (head == &slot) {
                owner->set_aio_ring_head(slot.next_owner);

                slot.next_owner = nullptr;

                return;
            }

            for (ring_slot* entry = head; entry != nullptr; entry = entry->next_owner) {
                if (entry->next_owner != &slot)
                    continue;

                entry->next_owner = slot.next_owner;
                slot.next_owner   = nullptr;

                return;
            }
        }
    }

    void clear_all_armed(ring_slot& slot) {
        const u64 previous = slot.armed_mask.exchange(0, memory_order::acq_rel);
        if (previous != 0)
            detail::state().armed_ring_bitmap.fetch_and(~(u64{1} << slot.pool_index),
                                                        memory_order::acq_rel);
    }

    u32 owner_ring_indices(proc::process* owner, u8* out, u32 capacity) {
        if (owner == nullptr || out == nullptr || capacity == 0)
            return 0;

        arch::interrupt_spinlock_guard guard(detail::state().owner_lock);

        u32 count = 0;

        for (ring_slot* slot = static_cast<ring_slot*>(owner->aio_ring_head());
             slot && count < capacity; slot = slot->next_owner) {
            out[count++] = static_cast<u8>(slot->pool_index);
        }

        return count;
    }

    void ring_lock::acquire() {
        const u32 cpu = arch::cpu::current_index();

        if (cpu < cpu_slots && depth[cpu] != 0) {
            ++depth[cpu];

            return;
        }

        lock.lock();

        if (cpu < cpu_slots)
            depth[cpu] = 1;
    }

    void ring_lock::release() {
        const u32 cpu = arch::cpu::current_index();

        if (cpu < cpu_slots && --depth[cpu] != 0)
            return;

        lock.unlock();
    }

    ring_guard::ring_guard(ring_lock& lock) : _gate(), _lock(lock) {
        _lock.acquire();
    }

    ring_guard::~ring_guard() {
        if (_held)
            _lock.release();

        _gate.unlock();
    }

    void ring_guard::unlock() {
        if (_held) {
            _lock.release();

            _held = false;
        }

        _gate.unlock();
    }

    void ring_guard::release_lock() {
        if (_held) {
            _lock.release();

            _held = false;
        }
    }

    void waiter_index_remove_number(u32 number);

    void parked_cleanup::release() {
        for (u32 i = 0; i < waiter_count; ++i) {
            waiter_index_remove_number(waiter_numbers[i]);
        }

        waiter_count = 0;

        if (pending == 0)
            return;

        // Claim the batch before releasing it: a detach that lands meanwhile
        // leaves pending nonzero for the next release.
        pending = 0;

        for (u32 i = 0; i < parked_slot_count; ++i) {
            handles[i] = mm::shptr<fs::open_file>{};

            if (operations[i] != nullptr) {
                operations[i]->release_owner();

                operations[i] = nullptr;
            }
        }
    }

    void waiter_index_insert(const ring_slot& slot, u32 park_index, const fs::file* key) {
        const u32 number = waiter_index_number(slot.pool_index, park_index);
        const u32 bucket = waiter_index_hash(key);

        auto& state = detail::state();

        state.waiter_bucket_locks[bucket].lock();

        state.waiter_index[number].key        = key;
        state.waiter_index[number].next       = state.waiter_index_heads[bucket];
        state.waiter_index[number].generation = slot.park[park_index].generation;
        state.waiter_index_heads[bucket]      = static_cast<u16>(number);

        state.waiter_bucket_locks[bucket].unlock();
    }

    void waiter_index_remove_number(u32 number) {
        auto& state = detail::state();

        const fs::file* key = state.waiter_index[number].key;
        if (key == nullptr)
            return;

        const u32 bucket = waiter_index_hash(key);

        state.waiter_bucket_locks[bucket].lock();

        u16* link = &state.waiter_index_heads[bucket];

        while (*link != waiter_index_none) {
            if (*link == number) {
                *link = state.waiter_index[number].next;

                break;
            }

            link = &state.waiter_index[*link].next;
        }

        state.waiter_index[number] = {};

        state.waiter_bucket_locks[bucket].unlock();
    }

    void waiter_index_remove(const ring_slot& slot, u32 park_index) {
        if (park_index < parked_slot_count)
            waiter_index_remove_number(waiter_index_number(slot.pool_index, park_index));
    }

    u32 ready_generation() {
        return detail::state().ready_generation.load(memory_order::acquire);
    }

    void note_device_ready(const fs::file*) {
        (void) detail::state().ready_generation.fetch_add(1, memory_order::acq_rel);

        if (astia_readiness_notify != nullptr)
            astia_readiness_notify();
    }

    void clear_waiter_hint(const ring_slot& slot, u32 park_index) {
        waiter_index_remove(slot, park_index);
    }

    void publish_waiter_hint(const ring_slot& slot, u32 park_index, const fs::file* key) {
        waiter_index_insert(slot, park_index, key);
    }

    astia_rings* rings_of(const ring_slot& slot) {
        return reinterpret_cast<astia_rings*>(const_cast<u8*>(slot.map));
    }

    mm::shptr<ring_slot> slot_at(u32 index) {
        if (index >= slot_count)
            return {};

        const optional<mm::shptr<ring_slot>> found = ring_registry().retain(index);

        return found ? found.value : mm::shptr<ring_slot>{};
    }

    mm::shptr<ring_slot> retain_slot(ring_slot& target) {
        mm::shptr<ring_slot> found;

        ring_registry().for_each([&](u32, u32, mm::shptr<ring_slot> const& slot) {
            if (!found && slot && slot.get() == &target)
                found = slot;
        });

        return found;
    }

    mm::shptr<ring_slot> slot_of(const astia_rings* ring) {
        const u64 address = reinterpret_cast<u64>(ring);

        proc::process* caller = proc::current_process();

        mm::shptr<ring_slot> found;

        ring_registry().for_each([&](u32, u32, mm::shptr<ring_slot> const& slot) {
            if (found || !slot || !slot->used)
                return;

            if (((caller == nullptr || !caller->memory_space().attached()) &&
                 reinterpret_cast<u64>(rings_of(*slot)) == address) ||
                (slot->owner.get() == caller && slot->user_base != 0 &&
                 address == slot->user_base +
                                (reinterpret_cast<u64>(rings_of(*slot)) & mm::page_mask)))
                found = slot;
        });

        return found;
    }

    bool ring_handle_ok(const ring_slot& slot, const astia_rings* ring) {
        if (ring == nullptr)
            return false;

        const u64 address = reinterpret_cast<u64>(ring);

        proc::process* caller = proc::current_process();

        if ((caller == nullptr || !caller->memory_space().attached()) &&
            address == reinterpret_cast<u64>(rings_of(slot)))
            return true;

        return slot.owner.get() == caller && slot.user_base != 0 &&
               address == slot.user_base +
                              (reinterpret_cast<u64>(rings_of(slot)) & mm::page_mask);
    }

    void detach_parked(ring_slot& slot, parked_cleanup& cleanup, bool completed_only) {
        for (u32 i = 0; i < parked_slot_count; ++i) {
            parked_op& op = slot.park[i];

            if (!op.used || (completed_only && !op.done))
                continue;

            if (cleanup.waiter_count < parked_slot_count)
                cleanup.waiter_numbers[cleanup.waiter_count++] =
                    static_cast<u16>(waiter_index_number(slot.pool_index, i));

            clear_armed(slot, i);
            clear_signalable(slot, i);
            clear_parked(slot, i);

            cleanup.handles[i]    = static_cast<mm::shptr<fs::open_file>&&>(op.handle);
            cleanup.operations[i] = op.operation;

            ++cleanup.pending;

            detail::state().parked_total.fetch_sub(1, memory_order::release);

            op.clear();
        }
    }

    void clear_slot(ring_slot& slot, parked_cleanup& cleanup) {
        struct cancel_request {
            mm::shptr<fs::open_file> handle;
            ::astia::io::operation*  operation = nullptr;
        };

        cancel_request cancels[parked_slot_count];

        u32 cancel_count = 0;

        mm::shptr<proc::process> owner;

        {
            ring_guard slot_guard(slot.lock);
            ring_guard cq_guard(slot.cq_lock);

            for (u32 i = 0; i < parked_slot_count; ++i) {
                if (slot.park[i].used && !slot.park[i].done &&
                    slot.park[i].operation != nullptr) {
                    cancels[cancel_count].handle    = slot.park[i].handle;
                    cancels[cancel_count].operation = slot.park[i].operation;

                    ++cancel_count;
                }
            }

            detach_parked(slot, cleanup);
            clear_all_armed(slot);
            clear_all_signalable(slot);
            clear_all_parked(slot);
            __builtin_memset(slot.map, 0, sizeof slot.map);

            slot.user_base = 0;
            slot.layout    = {};
            slot.waiters   = 0;

            slot.detached_ops.store(0, memory_order::relaxed);
            slot.continuation_ops.store(0, memory_order::relaxed);

            slot.detached_head = nullptr;

            if (slot.detached_reclaim)
                detail::state().reclaim_pending.fetch_sub(1, memory_order::release);

            slot.detached_reclaim    = false;
            slot.reclaim_in_progress = false;

            for (u32 i = 0; i < aio::kernel_ring_max_entries; ++i) {
                slot.pending_detached[i] = {};
            }

            slot.notify_pending  = false;
            slot.notify_signaled = 0;
            slot.notify_tail     = 0;
            slot.kernel_buffers  = false;
            slot.cq_reserved     = 0;
            owner                = static_cast<mm::shptr<proc::process>&&>(slot.owner);
            slot.used            = false;
            slot.state           = ring_slot::lifecycle::free;
        }

        remove_owner_ring(slot, owner.get());

        // Cancellation runs device and filesystem code and can re-enter AIO
        // readiness on this ring, so it runs only after both ring locks are
        // dropped.  The operations themselves stay alive in the cleanup
        // batch until the caller releases it.
        for (u32 i = 0; i < cancel_count; ++i) {
            cancels[i].operation->request().cancel_device(false,
                                                          core::cancel_reason::shutdown);
            cancels[i].operation->request().acknowledge();

            if (cancels[i].handle)
                cancels[i].handle->cancel(cancels[i].operation->request());
        }
    }

    void reap_completed(ring_slot& slot, parked_cleanup& cleanup) {
        detach_parked(slot, cleanup, true);
    }

    bool ring_layout_ok(const ring_slot& slot, const astia_rings* ring) {
        if (!ring_handle_ok(slot, ring) || !slot.layout.valid())
            return false;

        return slot.layout.header_matches(slot.map);
    }

    long map_ring_for_user(ring_slot& slot, u32 index, proc::process* owner, u64* out) {
        if (owner == nullptr || out == nullptr)
            return -ESRCH;

        auto& space = owner->memory_space();

        auto kernel = mm::address_space::kernel();

        if (!space.valid() || !kernel.valid())
            return -ESRCH;

        const u64 base  = proc::user_layout_policy::ring_base +
                          proc::user_layout_policy::ring_slot_span * index;
        const u64 first = reinterpret_cast<u64>(rings_of(slot));

        mm::mapping_transaction transaction(space, base, user_mapping_pages);

        for (u32 page = 0; page < user_mapping_pages; ++page) {
            const u64 offset = static_cast<u64>(page) * mm::page_size;

            const paddr_t phys = kernel.translate(first + offset);

            if (phys == mm::address_space::invalid ||
                !transaction.map(
                    base + offset, phys & ~mm::page_mask, 1,
                    mm::mapping_flags::present | mm::mapping_flags::writable |
                        mm::mapping_flags::user | mm::mapping_flags::no_execute))
                return -ENOMEM;
        }

        transaction.commit();

        slot.user_base = base;
        *out           = base + (first & mm::page_mask);

        return 0;
    }

    void unmap_ring_user(ring_slot& slot, proc::process* owner) {
        if (slot.user_base == 0)
            return;

        if (owner != nullptr && owner->memory_space().valid()) {
            auto& space = owner->memory_space();

            for (u32 page = 0; page < user_mapping_pages; ++page) {
                (void) space.unmap(slot.user_base +
                                   static_cast<u64>(page) * mm::page_size);
            }
        }

        slot.user_base = 0;
    }

    struct cq_notification {
        mm::shptr<proc::process> owner;
        u64                      generation_address = 0;
    };

    /// Caller holds cq_lock.  Marks a due notification as claimed and
    /// snapshots its target; delivery happens after the lock is dropped
    /// because signalling and futex wakeups take process locks and can
    /// re-enter the scheduler.
    static cq_notification claim_cq_notification(ring_slot& slot) {
        cq_notification note;

        if (!slot.layout.valid())
            return note;

        astia_cq_ring* cq = slot.layout.cq(slot.map);

        const u32 acknowledged =
            astia::atomic_ref(cq->notify_ack).load(astia::memory_order::acquire);
        const u32 cq_tail =
            astia::atomic_ref(cq->tail).load(astia::memory_order::acquire);
        const u32 cq_head =
            astia::atomic_ref(cq->head).load(astia::memory_order::relaxed);

        if (!ring::cq_notify_due(slot.notify_pending, acknowledged, slot.notify_signaled,
                                 slot.owner.get() != nullptr, cq_tail - cq_head, cq_tail,
                                 slot.notify_tail))
            return note;

        const u32 generation = astia::atomic_ref(cq->notify_generation)
                                   .fetch_add(1, astia::memory_order::acq_rel) +
                               1;

        slot.notify_pending  = true;
        slot.notify_signaled = generation;
        slot.notify_tail     = cq_tail;

        note.owner = slot.owner;

        if (slot.user_base != 0)
            note.generation_address = slot.user_base + slot.layout.cq_off +
                                      offsetof(astia_cq_ring, notify_generation);

        return note;
    }

    static void deliver_cq_notification(const cq_notification& note) {
        if (!note.owner)
            return;

        (void) note.owner->signals().send(signal_number::aio);
        note.owner->interrupt_signal_io(signal_number::aio);
        note.owner->wake_signal_waiters();

        // Userspace can also park on the generation word with FUTEX_WAIT
        // instead of owning SIGAIO.  Wake those waiters here: this is the
        // one place the generation moves, so a waiter that samples the
        // word before re-checking the CQ can never lose this wakeup.
        // The slot names its owner explicitly - this may run in another
        // process's context (detached completion from a foreign poll).
        if (note.generation_address != 0)
            (void) proc::futex_wake_for(note.owner.get(), note.generation_address,
                                        UINT32_MAX);
    }

    void cq_retrigger(ring_slot& slot) {
        cq_notification note;

        {
            ring_guard guard(slot.cq_lock);

            note = claim_cq_notification(slot);
        }

        deliver_cq_notification(note);
    }

    bool cq_post(ring_slot& slot, u64 user_data, i32 result) {
        cq_notification note;

        {
            ring_guard guard(slot.cq_lock);

            if (slot.layout.cq_pending(slot.map) >=
                slot.layout.cq_entries - slot.cq_reserved)
                return false;

            if (!slot.layout.post_cqe(slot.map, user_data, result))
                return false;

            note = claim_cq_notification(slot);
        }

        deliver_cq_notification(note);

        return true;
    }

    bool cq_reserve(ring_slot& slot, const astia_rings* ring, u32 count,
                    cq_reservation& reservation) {
        ring_guard guard(slot.cq_lock);

        if (ring == nullptr)
            return false;

        if (count > slot.layout.cq_entries ||
            slot.layout.cq_pending(slot.map) + slot.cq_reserved + count >
                slot.layout.cq_entries)
            return false;

        slot.cq_reserved += count;
        reservation.slot      = &slot;
        reservation.ring      = const_cast<astia_rings*>(ring);
        reservation.remaining = count;

        return true;
    }

    bool cq_post_reserved(cq_reservation& reservation, u64 user_data, i32 result) {
        if (reservation.slot == nullptr || reservation.remaining == 0)
            return false;

        ring_slot& slot = *reservation.slot;

        cq_notification note;

        {
            ring_guard guard(slot.cq_lock);

            if (!slot.layout.post_cqe(slot.map, user_data, result))
                return false;

            --slot.cq_reserved;
            --reservation.remaining;

            note = claim_cq_notification(slot);
        }

        deliver_cq_notification(note);

        return true;
    }

    void cq_release(cq_reservation& reservation) {
        if (reservation.slot == nullptr || reservation.remaining == 0)
            return;

        ring_guard guard(reservation.slot->cq_lock);

        reservation.slot->cq_reserved -= reservation.remaining;
        reservation.remaining = 0;
        reservation.slot      = nullptr;
        reservation.ring      = nullptr;
    }

    bool cq_post(astia_rings* ring, u64 user_data, i32 result) {
        mm::shptr<ring_slot> storage;

        ring_registry().for_each([&](u32, u32, mm::shptr<ring_slot> const& slot) {
            if (!storage && slot && slot->used && rings_of(*slot) == ring)
                storage = slot;
        });

        if (!storage)
            storage = slot_of(ring);

        if (!storage)
            return false;

        return cq_post(*storage, user_data, result);
    }

    bool cq_post_guarded(astia_rings* ring, u64 user_data, i32 result) {
        return cq_post(ring, user_data, result);
    }

    bool cq_has_capacity(const ring_slot& slot, const astia_rings* ring, u32 count) {
        if (ring == nullptr || !slot.layout.valid() ||
            !slot.layout.header_matches(slot.map) || count > slot.layout.cq_entries)
            return false;

        return slot.layout.cq_pending(slot.map) + slot.cq_reserved + count <=
               slot.layout.cq_entries;
    }

    void retire(u32 index) {
        mm::shptr<ring_slot> removed;

        if (ring_registry().remove(index, removed))
            detail::state().ring_ids.fetch_and(~(u64{1} << index), memory_order::acq_rel);
    }

    long setup(u32 entries, u32 flags, astia_rings** out) {
        if (out == nullptr || flags != 0 || entries == 0 ||
            entries > kernel_ring_max_entries)
            return -EINVAL;

        u32 sq = 1;

        while (sq < entries) {
            sq <<= 1;
        }

        const u32 cq = sq * 2 < 64 ? 64 : sq * 2;

        ring_guard pool_guard(ring_pool_lock());

        mm::shptr<ring_slot> slot_ptr;

        u32 index = 0;

        ring_registry().for_each(
            [&](u32 key, u32, mm::shptr<ring_slot> const& candidate) {
                if (slot_ptr || !candidate)
                    return;

                if (candidate->used || candidate->reclaiming.load(memory_order::acquire))
                    return;

                candidate->reclaiming.store(true, memory_order::release);

                slot_ptr = candidate;
                index    = key;
            });

        if (!slot_ptr) {
            // No reusable ring: claim the next id and allocate one.  A ring
            // slot is ~20 KiB of parked-operation tables, so it is allocated
            // only for rings that actually exist and reused for the rest of
            // the boot.
            const u64 ids = detail::state().ring_ids.load(memory_order::acquire);

            while (index < slot_count && (ids & (u64{1} << index)) != 0) {
                ++index;
            }

            if (index >= slot_count)
                return -ENFILE;

            // index is below slot_count (<= 64); the mask spells the bound out
            // so the shift is provably in range for the analyser.
            const u64 ring_bit = u64{1} << (index & 63u);

            slot_ptr = mm::share<ring_slot>();
            if (!slot_ptr)
                return -ENOMEM;

            if (!ring_registry().insert(index, 0, slot_ptr))
                return -ENOMEM;

            detail::state().ring_ids.fetch_or(ring_bit, memory_order::acq_rel);
            slot_ptr->reclaiming.store(true, memory_order::release);
        }

        ring_slot& slot = *slot_ptr;

        pool_guard.release_lock();

        {
            ring_guard guard(slot.lock);

            slot.pool_index          = index;
            slot.sq_claimed          = false;
            slot.sq_claim_generation = 0;
            slot.sq_claim_head       = 0;
            slot.state               = ring_slot::lifecycle::reclaiming;

            ++slot.generation;
            slot.lifecycle_generation.store(slot.generation, memory_order::release);
        }

        proc::process* current = proc::current_process();
        if (current == nullptr) {
            ring_guard guard(slot.lock);

            slot.reclaiming.store(false, memory_order::release);

            slot.state = ring_slot::lifecycle::free;

            return -ENFILE;
        }

        slot.owner = proc::retain_process(current->pid());

        if (!slot.owner) {
            ring_guard guard(slot.lock);

            slot.reclaiming.store(false, memory_order::release);

            slot.state = ring_slot::lifecycle::free;

            return -ENFILE;
        }

        add_owner_ring(slot);

        const ring_layout layout = ring_layout::make(sq, cq);

        astia_rings* r = rings_of(slot);

        {
            ring_guard guard(slot.lock);

            slot.layout   = layout;
            r->magic      = RINGS_MAGIC;
            r->version    = API_VERSION;
            r->features   = FEAT_SINGLE_MMAP;
            r->sq_entries = layout.sq_entries;
            r->cq_entries = layout.cq_entries;
            r->sq_off     = layout.sq_off;
            r->cq_off     = layout.cq_off;
            r->sqes_off   = layout.sqes_off;
            r->cqes_off   = layout.cqes_off;

            astia_sq_ring* sqp = layout.sq(slot.map);

            sqp->mask    = layout.sq_mask;
            sqp->entries = layout.sq_entries;

            astia_cq_ring* cqp = layout.cq(slot.map);

            cqp->mask    = layout.cq_mask;
            cqp->entries = layout.cq_entries;
        }

        astia_rings*   visible = r;
        proc::process* owner   = proc::current_process();

        if (owner != nullptr && owner->memory_space().valid()) {
            u64        user_address = 0;
            const long rc = map_ring_for_user(slot, index, owner, &user_address);
            if (rc < 0) {
                clear_slot(slot, slot.cleanup);
                slot.cleanup.release();
                slot.reclaiming.store(false, memory_order::release);

                return rc;
            }

            visible = reinterpret_cast<astia_rings*>(user_address);
        }

        if (!memory::copy_out(
                span<u8>::bytes(reinterpret_cast<u64>(out), sizeof(astia_rings*)),
                &visible)) {
            unmap_ring_user(slot, owner);
            clear_slot(slot, slot.cleanup);
            slot.cleanup.release();
            slot.reclaiming.store(false, memory_order::release);

            return -EFAULT;
        }

        {
            ring_guard guard(slot.lock);

            slot.used  = true;
            slot.state = ring_slot::lifecycle::active;

            slot.reclaiming.store(false, memory_order::release);
        }

        return 0;
    }

    long destroy(astia_rings* ring) {
        ring_guard           pool_guard(ring_pool_lock());
        mm::shptr<ring_slot> slot = slot_of(ring);

        if (!slot || !ring_layout_ok(*slot, ring))
            return -EINVAL;

        proc::process* owner = slot->owner.get();

        const u64 lifecycle_generation =
            slot->lifecycle_generation.load(memory_order::acquire);

        astia_rings* const ring_identity = rings_of(*slot);

        // A ring is process-owned: another process must not be able to tear it
        // down under its owner.  The deferred reclaim path unmaps through
        // slot->owner, but an explicit destroy always belongs to the owner.
        // Compare the process object rather than its pid: slot->owner holds a
        // reference, so the object cannot be freed (and its pid recycled)
        // while the ring exists, and every thread of the owner matches.
        // No logging here: this runs under the ring-pool lock with interrupts
        // masked, and the MIPS syscall entry already prints the IODESTROY
        // attribution before dispatch.
        if (owner != nullptr && owner != proc::current_process())
            return -EPERM;

        // The slot keepalive above is what keeps *slot valid; drop the pool
        // lock before taking the slot lock (ring_lock -> pool only).
        pool_guard.release_lock();

        ring_guard ring_lock_guard(slot->lock);

        if (!slot->used || slot->owner.get() != owner ||
            slot->state != ring_slot::lifecycle::active ||
            slot->lifecycle_generation.load(memory_order::acquire) !=
                lifecycle_generation ||
            rings_of(*slot) != ring_identity || !ring_handle_ok(*slot, ring) ||
            slot->reclaiming.load(memory_order::acquire)) {
            ring_lock_guard.unlock();

            return -EBUSY;
        }

        slot->state = ring_slot::lifecycle::reclaiming;

        slot->reclaiming.store(true, memory_order::release);

        parked_cleanup& cleanup = slot->cleanup;

        reap_completed(*slot, cleanup);

        mm::shptr<core::clsource>
            detached_sources[resource_limits::queue::aio_parked_operations]{};

        u32 detached_count = 0;

        for (runner::detached_state* entry = slot->detached_head;
             entry != nullptr &&
             detached_count < resource_limits::queue::aio_parked_operations;
             entry = entry->next) {
            detached_sources[detached_count++] = entry->cancel;
        }

        ring_lock_guard.unlock();

        for (u32 i = 0; i < detached_count; ++i) {
            if (detached_sources[i])
                (void) detached_sources[i]->cancel(core::cancel_reason::request);
        }

        {
            ring_guard guard(slot->lock);

            if (slot->waiters != 0 || slot->sq_claimed ||
                slot->detached_ops.load(memory_order::acquire) != 0 ||
                slot->continuation_ops.load(memory_order::acquire) != 0) {
                slot->state = ring_slot::lifecycle::active;
                slot->used  = true;

                slot->reclaiming.store(false, memory_order::release);
                guard.unlock();
                cleanup.release();

                return -EBUSY;
            }

            for (u32 i = 0; i < parked_slot_count; ++i) {
                if (slot->park[i].used) {
                    slot->state = ring_slot::lifecycle::active;
                    slot->used  = true;

                    slot->reclaiming.store(false, memory_order::release);
                    guard.unlock();
                    cleanup.release();

                    return -EBUSY;
                }
            }

            for (u32 i = 0; i < aio::kernel_ring_max_entries; ++i) {
                if (slot->pending_detached[i].used && slot->pending_detached[i].ready) {
                    slot->state = ring_slot::lifecycle::active;
                    slot->used  = true;

                    slot->reclaiming.store(false, memory_order::release);
                    guard.unlock();
                    cleanup.release();

                    return -EBUSY;
                }
            }

            slot->state = ring_slot::lifecycle::reclaiming;
            slot->used  = false;
        }

        unmap_ring_user(*slot, owner);
        clear_slot(*slot, cleanup);
        cleanup.release();

        {
            ring_guard pool_flip(ring_pool_lock());

            slot->used = false;

            slot->reclaiming.store(false, memory_order::release);
        }

        ::astia::io::aio::prune_deferred_ready();

        return 0;
    }
} // namespace astia::io::aio::ring
