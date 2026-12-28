#pragma once

#include <astia/arch/platform.hpp>
#include <astia/atomic.hpp>
#include <astia/core/spinlock.hpp>
#include <astia/di/context.hpp>
#include <astia/di/failure.hpp>
#include <astia/mm/shptr.hpp>
#include <astia/rcu/tree.hpp>
#include <astia/resource_limits.hpp>

#include "aio.hpp"
#include "ready_list.hpp"

#include <new>

namespace astia::io::aio::ring {
    struct ring_slot;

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

    inline constexpr u32 waiter_index_buckets =
        resource_limits::queue::aio_waiter_buckets;
    inline constexpr u16 waiter_index_none = 0xffff;

    /// Per-ring recursive lock (one depth per CPU).  Lock order: a slot lock
    /// may be held while taking the ring pool lock, never the other way round.
    struct ring_lock {
        core::spinlock       lock;
        static constexpr u32 cpu_slots = arch::platform::max_cpu_count;
        u32                  depth[cpu_slots]{};

        void acquire();
        void release();
    };
} // namespace astia::io::aio::ring

namespace astia::io::aio {
    struct aio_state {
        struct waiter_index_entry {
            const fs::file* key        = nullptr;
            u16             next       = ring::waiter_index_none;
            u64             generation = 0;
        };

        ready_list          ready_files{};
        user_memory_adapter user_memory{};

        rcu::tree<u32, mm::shptr<ring::ring_slot>> ring_registry{};
        alignas(8) atomic<u64> ring_ids{0};

        core::spinlock     waiter_bucket_locks[ring::waiter_index_buckets];
        u16                waiter_index_heads[ring::waiter_index_buckets];
        waiter_index_entry waiter_index[ring::slot_count * ring::parked_slot_count];

        atomic<u32>     ready_generation{0};
        core::spinlock  owner_lock;
        ring::ring_lock ring_pool_lock;
        atomic<u32>     parked_total{0};
        atomic<u32>     reclaim_pending{0};
        alignas(8) atomic<u64> armed_ring_bitmap{0};
        alignas(8) atomic<u64> parked_ring_bitmap{0};
        u64 next_request_generation = 1;

        aio_state() {
            for (u32 i = 0; i < ring::waiter_index_buckets; ++i) {
                waiter_index_heads[i] = ring::waiter_index_none;
            }
        }
    };

    namespace detail {
        /// Return the context-owned AIO state, allocating it on first use.
        /// The boot context exists before the heap, while AIO starts after
        /// the heap step, so the state is allocated lazily.
        inline aio_state& state() {
            auto& context = di::current();

            if (auto* existing = context.get<aio_state>())
                return *existing;

            static core::spinlock init_lock;
            core::spinlock_guard  guard(init_lock);

            if (auto* existing = context.get<aio_state>())
                return *existing;

            auto value = mm::shptr<aio_state>(new aio_state());
            if (!value)
                di::fail("AIO state allocation failed");

            context.adopt(static_cast<mm::shptr<aio_state>&&>(value));

            return *context.resolve<aio_state>();
        }
    } // namespace detail
} // namespace astia::io::aio
