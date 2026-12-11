#include "ring.hpp"

#include <astia/api/errno.h>
#include <astia/atomic.hpp>
#include <astia/memory.hpp>
#include <astia/proc/user_layout.hpp>

#include "runner.hpp"

#include <new>

extern "C" void astia_readiness_notify() __attribute__((weak));

namespace astia::io::aio::ring {
    static_assert(alignof(ring_slot) >= mm::page_size);
    static_assert(mapping_bytes <= sizeof(ring_slot::map));

    ring_slot* g_slots[slot_count];
    ring_lock  g_ring_pool_lock;

    namespace {
        constexpr u32 waiter_index_buckets = resource_limits::queue::aio_waiter_buckets;
        constexpr u16 waiter_index_none    = 0xffff;

        struct waiter_index_entry {
            const fs::file* key  = nullptr;
            u16             next = waiter_index_none;
        };

        core::spinlock g_waiter_bucket_locks[waiter_index_buckets];
        u16            g_waiter_index_heads[waiter_index_buckets] = {
            waiter_index_none, waiter_index_none, waiter_index_none, waiter_index_none,
            waiter_index_none, waiter_index_none, waiter_index_none, waiter_index_none,
            waiter_index_none, waiter_index_none, waiter_index_none, waiter_index_none,
            waiter_index_none, waiter_index_none, waiter_index_none, waiter_index_none,
            waiter_index_none, waiter_index_none, waiter_index_none, waiter_index_none,
            waiter_index_none, waiter_index_none, waiter_index_none, waiter_index_none,
            waiter_index_none, waiter_index_none, waiter_index_none, waiter_index_none,
            waiter_index_none, waiter_index_none, waiter_index_none, waiter_index_none};
        waiter_index_entry g_waiter_index[slot_count * parked_slot_count];
        atomic<u64>        g_ready_generation{0};

        u32 waiter_index_hash(const fs::file* key) {
            return (static_cast<u32>(reinterpret_cast<u64>(key) >> 4) &
                    (waiter_index_buckets - 1));
        }

        u32 waiter_index_number(u32 slot, u32 park_index) {
            return slot * parked_slot_count + park_index;
        }

        struct owner_ring_entry {
            proc::process* owner = nullptr;
            u8             count = 0;
            u8             indices[slot_count]{};
        };

        core::spinlock   g_owner_lock;
        owner_ring_entry g_owner_rings[slot_count];

        void add_owner_ring(ring_slot& slot) {
            if (!slot.owner)
                return;

            arch::interrupt_spinlock_guard guard(g_owner_lock);
            owner_ring_entry*              target = nullptr;

            for (u32 i = 0; i < slot_count; ++i) {
                owner_ring_entry& entry = g_owner_rings[i];

                if (entry.owner == slot.owner.get()) {
                    target = &entry;

                    break;
                }

                if (entry.owner == nullptr && target == nullptr)
                    target = &entry;
            }

            if (target == nullptr)
                return;

            target->owner = slot.owner.get();

            for (u32 i = 0; i < target->count; ++i) {
                if (target->indices[i] == slot.pool_index)
                    return;
            }

            if (target->count < slot_count)
                target->indices[target->count++] = slot.pool_index;
        }

        void remove_owner_ring(ring_slot& slot) {
            if (!slot.owner)
                return;

            arch::interrupt_spinlock_guard guard(g_owner_lock);

            for (u32 i = 0; i < slot_count; ++i) {
                owner_ring_entry& entry = g_owner_rings[i];

                if (entry.owner != slot.owner.get())
                    continue;

                for (u32 j = 0; j < entry.count; ++j) {
                    if (entry.indices[j] != slot.pool_index)
                        continue;

                    for (u32 k = j + 1; k < entry.count; ++k) {
                        entry.indices[k - 1] = entry.indices[k];
                    }

                    --entry.count;

                    if (entry.count == 0)
                        entry.owner = nullptr;

                    return;
                }

                return;
            }
        }
    }

    void clear_all_armed(ring_slot& slot) {
        const u64 previous = slot.armed_mask.exchange(0, memory_order::acq_rel);
        if (previous != 0)
            g_armed_ring_bitmap.fetch_and(~(u64{1} << slot.pool_index),
                                          memory_order::acq_rel);
    }

    u32 owner_ring_indices(proc::process* owner, u8* out, u32 capacity) {
        if (owner == nullptr || out == nullptr || capacity == 0)
            return 0;

        arch::interrupt_spinlock_guard guard(g_owner_lock);

        for (u32 i = 0; i < slot_count; ++i) {
            const owner_ring_entry& entry = g_owner_rings[i];

            if (entry.owner != owner)
                continue;

            const u32 count = entry.count < capacity ? entry.count : capacity;

            for (u32 j = 0; j < count; ++j) {
                out[j] = entry.indices[j];
            }

            return count;
        }

        return 0;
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

    void parked_cleanup::release() {
        if (pending == 0)
            return;

        // Claim the batch before releasing it: a detach that lands meanwhile
        // leaves pending nonzero for the next release.
        pending = 0;

        for (u32 i = 0; i < parked_slot_count; ++i) {
            entries[i].release();

            handles[i] = mm::shptr<fs::open_file>{};
        }
    }

    void waiter_index_insert(const ring_slot& slot, u32 park_index, const fs::file* key) {
        const u32 number = waiter_index_number(slot.pool_index, park_index);
        const u32 bucket = waiter_index_hash(key);

        g_waiter_bucket_locks[bucket].lock();

        g_waiter_index[number].key   = key;
        g_waiter_index[number].next  = g_waiter_index_heads[bucket];
        g_waiter_index_heads[bucket] = static_cast<u16>(number);

        g_waiter_bucket_locks[bucket].unlock();
    }

    void waiter_index_remove(const ring_slot& slot, u32 park_index) {
        const u32 number = waiter_index_number(slot.pool_index, park_index);

        const fs::file* key = g_waiter_index[number].key;
        if (key == nullptr)
            return;

        const u32 bucket = waiter_index_hash(key);

        g_waiter_bucket_locks[bucket].lock();

        u16* link = &g_waiter_index_heads[bucket];

        while (*link != waiter_index_none) {
            if (*link == number) {
                *link = g_waiter_index[number].next;

                break;
            }

            link = &g_waiter_index[*link].next;
        }

        g_waiter_index[number] = {};

        g_waiter_bucket_locks[bucket].unlock();
    }

    u64 ready_generation() {
        return g_ready_generation.load(memory_order::acquire);
    }

    void note_device_ready(const fs::file*) {
        (void) g_ready_generation.fetch_add(1, memory_order::acq_rel);

        if (astia_readiness_notify != nullptr)
            astia_readiness_notify();
    }

    void clear_waiter_hint(const ring_slot& slot, u32 park_index) {
        waiter_index_remove(slot, park_index);
    }

    void publish_waiter_hint(const ring_slot& slot, u32 park_index, const fs::file* key) {
        waiter_index_insert(slot, park_index, key);
    }

    void snapshot_waiters(const fs::file* key,
                          bool (&indexed)[slot_count][parked_slot_count]) {
        arch::interrupt_guard index_gate;

        const u32 bucket = waiter_index_hash(key);

        g_waiter_bucket_locks[bucket].lock();

        for (u16 n = g_waiter_index_heads[bucket]; n != waiter_index_none;
             n     = g_waiter_index[n].next) {
            if (g_waiter_index[n].key == key)
                indexed[n / parked_slot_count][n % parked_slot_count] = true;
        }

        g_waiter_bucket_locks[bucket].unlock();
    }

    astia_rings* rings_of(const ring_slot& slot) {
        return reinterpret_cast<astia_rings*>(const_cast<u8*>(slot.map));
    }

    ring_slot* slot_of(const astia_rings* ring) {
        const u64 address = reinterpret_cast<u64>(ring);

        proc::process* caller = proc::current_process();

        for (u32 i = 0; i < slot_count; ++i) {
            if (g_slots[i] != nullptr && g_slots[i]->used &&
                (((caller == nullptr || !caller->memory_space().attached()) &&
                  reinterpret_cast<u64>(rings_of(*g_slots[i])) == address) ||
                 (g_slots[i]->owner.get() == caller && g_slots[i]->user_base != 0 &&
                  address == g_slots[i]->user_base +
                                 (reinterpret_cast<u64>(rings_of(*g_slots[i])) &
                                  mm::page_mask))))
                return g_slots[i];
        }

        return nullptr;
    }

    void detach_parked(ring_slot& slot, parked_cleanup& cleanup, bool completed_only) {
        for (u32 i = 0; i < parked_slot_count; ++i) {
            parked_op& op = slot.park[i];

            if (!op.used || (completed_only && !op.done))
                continue;

            clear_waiter_hint(slot, i);
            clear_armed(slot, i);
            clear_signalable(slot, i);

            cleanup.entries[i] = static_cast<mm::iovec&&>(op.entries);
            cleanup.handles[i] = static_cast<mm::shptr<fs::open_file>&&>(op.handle);

            ++cleanup.pending;

            parked_total.fetch_sub(1, memory_order::release);

            op.clear();
        }
    }

    void clear_slot(ring_slot& slot, parked_cleanup& cleanup) {
        for (u32 i = 0; i < parked_slot_count; ++i) {
            if (slot.park[i].used && !slot.park[i].done) {
                if (slot.park[i].operation != nullptr) {
                    slot.park[i].operation->request().cancel_device(
                        false, core::cancel_reason::shutdown);
                    slot.park[i].operation->request().acknowledge();

                    if (slot.park[i].handle)
                        slot.park[i].handle->cancel(slot.park[i].operation->request());
                }
            }
        }

        detach_parked(slot, cleanup);
        clear_all_armed(slot);
        clear_all_signalable(slot);
        remove_owner_ring(slot);
        __builtin_memset(slot.map, 0, sizeof slot.map);

        slot.user_base = 0;
        slot.layout    = {};
        slot.waiters   = 0;

        slot.detached_ops.store(0, memory_order::relaxed);

        slot.detached_head = nullptr;

        if (slot.detached_reclaim)
            reclaim_pending.fetch_sub(1, memory_order::release);

        slot.detached_reclaim = false;

        for (u32 i = 0; i < aio::kernel_ring_max_entries; ++i) {
            slot.pending_detached[i] = {};
        }

        slot.notify_pending  = false;
        slot.notify_signaled = 0;
        slot.kernel_buffers  = false;
        slot.owner           = {};
        slot.used            = false;
    }

    void reap_completed(ring_slot& slot, parked_cleanup& cleanup) {
        detach_parked(slot, cleanup, true);
    }

    bool ring_layout_ok(const ring_slot& slot, const astia_rings* ring) {
        if (ring == nullptr || !slot.layout.valid())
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

        const u64 base = proc::user_layout_policy::ring_base +
                         proc::user_layout_policy::ring_slot_span * index;
        const u64 first = reinterpret_cast<u64>(rings_of(slot));

        mm::mapping_transaction transaction(space, base, user_mapping_pages);

        for (u32 page = 0; page < user_mapping_pages; ++page) {
            const u64 offset = static_cast<u64>(page) * mm::page_size;

            const paddr_t phys = kernel.translate(first + offset);

            if (phys == mm::address_space::invalid ||
                !transaction.map_4k(base + offset, phys & ~mm::page_mask,
                                    mm::mapping_flags::present |
                                        mm::mapping_flags::writable |
                                        mm::mapping_flags::user))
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

    void cq_retrigger(ring_slot& slot) {
        if (!slot.layout.valid())
            return;

        astia_cq_ring* cq = slot.layout.cq(slot.map);

        const u32 acknowledged =
            astia::atomic_ref(cq->notify_ack).load(astia::memory_order::acquire);

        if (slot.notify_pending && acknowledged == slot.notify_signaled)
            slot.notify_pending = false;

        if (!slot.notify_pending && slot.layout.cq_pending(slot.map) != 0 && slot.owner) {
            const u32 generation = astia::atomic_ref(cq->notify_generation)
                                       .fetch_add(1, astia::memory_order::acq_rel) +
                                   1;

            slot.notify_pending  = true;
            slot.notify_signaled = generation;

            (void) slot.owner->signals().send(signal_number::aio);
            slot.owner->wake_signal_waiters();
        }
    }

    bool cq_post(ring_slot& slot, u64 user_data, i32 result) {
        if (!slot.layout.post_cqe(slot.map, user_data, result))
            return false;

        cq_retrigger(slot);

        return true;
    }

    bool cq_post(astia_rings* ring, u64 user_data, i32 result) {
        ring_slot* storage = nullptr;

        for (u32 i = 0; i < slot_count; ++i) {
            if (g_slots[i] != nullptr && g_slots[i]->used &&
                rings_of(*g_slots[i]) == ring) {
                storage = g_slots[i];

                break;
            }
        }

        if (storage == nullptr)
            storage = slot_of(ring);

        if (storage == nullptr)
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

        return slot.layout.cq_pending(slot.map) <= slot.layout.cq_entries - count;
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

        ring_guard pool_guard(g_ring_pool_lock);

        for (u32 i = 0; i < slot_count; ++i) {
            ring_slot* slot_ptr = g_slots[i];

            if (slot_ptr != nullptr &&
                (slot_ptr->used || slot_ptr->reclaiming.load(memory_order::acquire)))
                continue;

            if (slot_ptr == nullptr) {
                // A ring slot is ~900 KiB of parked-operation tables.
                // Allocate it for rings that actually exist instead of
                // reserving slot_count of them in BSS; the slot is reused
                // for the rest of the boot.
                slot_ptr = new (std::nothrow) ring_slot{};
                if (slot_ptr == nullptr)
                    return -ENOMEM;

                // Value-initialisation already zeroes the slot; spell it out
                // so the static analyser does not treat heap-backed members
                // as indeterminate when the slot is cleared below.
                __builtin_memset(static_cast<void*>(slot_ptr), 0, sizeof *slot_ptr);

                g_slots[i] = slot_ptr;
            }

            ring_slot& slot = *slot_ptr;

            slot.pool_index = i;

            clear_slot(slot, slot.cleanup);
            slot.cleanup.release();

            slot.used = true;

            proc::process* current = proc::current_process();
            if (current == nullptr) {
                slot.used = false;

                continue;
            }

            slot.owner = proc::retain_process(current->pid());

            if (!slot.owner) {
                slot.used = false;

                continue;
            }

            add_owner_ring(slot);

            const ring_layout layout = ring_layout::make(sq, cq);

            slot.layout = layout;

            astia_rings* r = rings_of(slot);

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

            astia_rings*   visible = r;
            proc::process* owner   = proc::current_process();

            if (owner != nullptr && owner->memory_space().valid()) {
                u64        user_address = 0;
                const long rc = map_ring_for_user(slot, i, owner, &user_address);
                if (rc < 0) {
                    clear_slot(slot, slot.cleanup);
                    slot.cleanup.release();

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

                return -EFAULT;
            }

            return 0;
        }

        return -ENFILE;
    }

    long destroy(astia_rings* ring) {
        ring_guard pool_guard(g_ring_pool_lock);
        ring_slot* slot = slot_of(ring);

        if (slot == nullptr || !ring_layout_ok(*slot, ring))
            return -EINVAL;

        ring_guard ring_lock_guard(slot->lock);

        parked_cleanup& cleanup = slot->cleanup;

        reap_completed(*slot, cleanup);

        for (runner::detached_state* entry = slot->detached_head; entry != nullptr;
             entry                         = entry->next) {
            (void) entry->cancel->cancel(core::cancel_reason::request);
        }

        if (slot->waiters != 0 || slot->detached_ops.load(memory_order::acquire) != 0) {
            ring_lock_guard.unlock();
            pool_guard.unlock();
            cleanup.release();

            return -EBUSY;
        }

        for (u32 i = 0; i < parked_slot_count; ++i) {
            if (slot->park[i].used) {
                ring_lock_guard.unlock();
                pool_guard.unlock();
                cleanup.release();

                return -EBUSY;
            }
        }

        pool_guard.release_lock();
        unmap_ring_user(*slot, proc::current_process());
        clear_slot(*slot, cleanup);
        ring_lock_guard.unlock();
        cleanup.release();

        {
            ring_guard pool_flip(g_ring_pool_lock);

            slot->used = false;
        }

        ::astia::io::aio::prune_deferred_ready();

        return 0;
    }
} // namespace astia::io::aio::ring
