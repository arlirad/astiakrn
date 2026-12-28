#include "runner.hpp"

#include <astia/api/errno.h>
#include <astia/core/det_task.hpp>

#include "ring.hpp"

#include <new>

namespace astia::io::aio::runner {
    namespace {
        void release_continuation(ring::ring_slot& slot, detached_state& state) {
            u8 expected = 1;

            if (state.continuation_state.compare_exchange_strong(
                    expected, 2, astia::memory_order::acq_rel))
                slot.continuation_ops.fetch_sub(1, astia::memory_order::acq_rel);
        }

        void abandon_continuation(ring::ring_slot& slot, detached_state& state) {
            u8 expected = 0;

            if (state.continuation_state.compare_exchange_strong(
                    expected, 2, astia::memory_order::acq_rel))
                slot.continuation_ops.fetch_sub(1, astia::memory_order::acq_rel);
        }

        void unlink(ring::ring_slot& slot, detached_state* state) {
            if (slot.detached_head == state) {
                slot.detached_head = state->next;

                return;
            }

            for (detached_state* entry = slot.detached_head; entry != nullptr;
                 entry                 = entry->next) {
                if (entry->next == state) {
                    entry->next = state->next;

                    return;
                }
            }
        }
    } // namespace

    mm::shptr<detached_state> make_state(ring::ring_slot& slot, u64 user_data) {
        // Owner-less rings exist only in host tests; they share the same
        // never-cancelled source as default-constructed tokens.
        auto state = mm::share<detached_state>(
            slot.owner ? slot.owner->cancellation_root() : core::unrestricted_source);

        if (!state || !state->cancel)
            return {};

        state->user_data = user_data;

        return state;
    }

    core::cltoken token(const detached_state* state) {
        return state == nullptr || !state->cancel ? core::cltoken{}
                                                  : state->cancel->token();
    }

    mm::shptr<core::clsource> retain_source(ring::ring_slot&     slot,
                                            const core::cltoken& token) {
        for (detached_state* entry = slot.detached_head; entry != nullptr;
             entry                 = entry->next) {
            if (entry->cancel.get() == token.source())
                return entry->cancel;
        }

        return {};
    }

    astia::atomic<bool>* result_seal(ring::ring_slot& slot, const core::cltoken& token) {
        for (detached_state* entry = slot.detached_head; entry != nullptr;
             entry                 = entry->next) {
            if (entry->cancel.get() == token.source())
                return &entry->result_sealed;
        }

        return nullptr;
    }

    bool reclaim_pending(ring::ring_slot& slot, astia_rings* ring) {
        mm::shptr<core::clsource> sources[kernel_ring_max_entries]{};

        u64 user_data[kernel_ring_max_entries]{};
        u64 generations[kernel_ring_max_entries]{};
        u32 count = 0;

        {
            ring::ring_guard guard(slot.lock);

            for (u32 index = 0;
                 index < kernel_ring_max_entries && count < kernel_ring_max_entries;
                 ++index) {
                auto& pending = slot.pending_detached[index];

                if (!pending.used || pending.ready)
                    continue;

                detached_state* state = nullptr;

                for (detached_state* entry = slot.detached_head; entry != nullptr;
                     entry                 = entry->next) {
                    if (entry->pending_index == index &&
                        entry->pending_generation == pending.generation) {
                        state = entry;

                        break;
                    }
                }

                if (state == nullptr)
                    continue;

                state->abandoned.store(true, astia::memory_order::release);

                sources[count]     = state->cancel;
                user_data[count]   = pending.user_data;
                generations[count] = pending.generation;

                unlink(slot, state);
                slot.detached_ops.fetch_sub(1, astia::memory_order::acq_rel);
                abandon_continuation(slot, *state);
                ++count;
            }
        }

        for (u32 i = 0; i < count; ++i) {
            if (sources[i])
                sources[i]->cancel(core::cancel_reason::request);

            if (!ring::cq_post(ring, user_data[i], -ECANCELED)) {
                ring::ring_guard guard(slot.lock);

                for (u32 index = 0; index < kernel_ring_max_entries; ++index) {
                    auto& pending = slot.pending_detached[index];

                    if (pending.used && !pending.ready &&
                        pending.generation == generations[i] &&
                        pending.user_data == user_data[i]) {
                        pending.result = -ECANCELED;
                        pending.ready  = true;

                        break;
                    }
                }
            }
            else {
                ring::ring_guard guard(slot.lock);

                for (u32 index = 0; index < kernel_ring_max_entries; ++index) {
                    auto& pending = slot.pending_detached[index];

                    if (pending.used && pending.generation == generations[i] &&
                        pending.user_data == user_data[i]) {
                        pending = {};

                        break;
                    }
                }
            }
        }

        return count != 0;
    }

    bool launch(core::task<aio_result> operation, mm::shptr<detached_state> state,
                ring::ring_slot& slot, astia_rings* ring, const astia_sqe& sqe) {
        if (!operation.valid() || !state)
            return false;

        u32 completion_index = 0;

        // Claim the completion record before the body can run.  Once the
        // operation has executed, its result must land in either the CQ or
        // this entry, so the SQE may only fail to be accepted while nothing
        // has happened yet.
        {
            ring::ring_guard guard(slot.lock);

            if (!ring::reserve_detached_cqe(slot, sqe.user_data, completion_index)) {
                // No detached record is free.  Preserve the documented
                // submission contract: refuse the operation (it never runs) but
                // still consume the SQE with an -EBUSY completion when the CQ
                // can accept one.  A caller that has room for neither this CQE
                // nor a detached record gets a short submit return with the SQE
                // left queued, never a replayed side effect.
                guard.unlock();

                return ring::cq_post(ring, sqe.user_data, -EBUSY);
            }

            state->pending_index = completion_index;
            state->pending_generation =
                slot.pending_detached[completion_index].generation;

            state->next        = slot.detached_head;
            slot.detached_head = state.get();

            slot.detached_ops.fetch_add(1, astia::memory_order::acq_rel);
            slot.continuation_ops.fetch_add(1, astia::memory_order::acq_rel);
        }

        const core::det_task driver = core::det_task::then(
            static_cast<core::task<aio_result>&&>(operation),
            [state, slot_ptr = &slot, ring, sqe,
             completion_index](optional<aio_result> completed) {
                detached_state* state_ptr = state.get();

                if (state_ptr == nullptr)
                    return;

                u8 expected = 0;

                if (!state_ptr->continuation_state.compare_exchange_strong(
                        expected, 1, astia::memory_order::acq_rel))
                    return;

                struct continuation_guard {
                    ring::ring_slot* slot;
                    detached_state*  state;

                    ~continuation_guard() {
                        if (slot != nullptr && state != nullptr)
                            release_continuation(*slot, *state);
                    }
                } lifetime{slot_ptr, state_ptr};

                if (state_ptr->abandoned.load(astia::memory_order::acquire))
                    return;

                aio_result result =
                    completed ? completed.value : aio_result(completed.error);
                const core::cltoken token = runner::token(state_ptr);

                if (token.canceled() &&
                    !state_ptr->result_sealed.load(astia::memory_order::acquire))
                    result = aio_result(-ECANCELED);

                {
                    // Claim and unlink under the lock, then publish outside
                    // it.  CQ notification can wake code that immediately
                    // re-enters this ring.
                    ring::ring_guard guard(slot_ptr->lock);

                    if (state_ptr->abandoned.load(astia::memory_order::acquire))
                        return;

                    if (!slot_ptr->pending_detached[completion_index].used ||
                        slot_ptr->pending_detached[completion_index].generation !=
                            state_ptr->pending_generation)
                        return;

                    unlink(*slot_ptr, state_ptr);
                    guard.unlock();

                    bool posted = true;

                    if (result.kind() == aio_result::state::complete)
                        posted =
                            slot_ptr->layout.valid()
                                ? ring::cq_post(*slot_ptr, sqe.user_data, result.value())
                                : ring::cq_post(ring, sqe.user_data, result.value());

                    ring::ring_guard publish_guard(slot_ptr->lock);

                    if (state_ptr->abandoned.load(astia::memory_order::acquire))
                        return;

                    if (result.kind() == aio_result::state::complete && !posted)
                        ring::publish_detached_cqe(*slot_ptr, completion_index,
                                                   result.value());
                    else
                        ring::release_detached_cqe(*slot_ptr, completion_index);

                    slot_ptr->detached_ops.fetch_sub(1, astia::memory_order::acq_rel);
                }

                state_ptr->consumed.store(result.kind() != aio_result::state::retry,
                                          astia::memory_order::release);
            });

        if (!driver.started) {
            abandon_continuation(slot, *state);

            ring::ring_guard guard(slot.lock);

            unlink(slot, state.get());
            ring::release_detached_cqe(slot, completion_index);
            slot.detached_ops.fetch_sub(1, astia::memory_order::acq_rel);

            return false;
        }

        return state->consumed.load(astia::memory_order::acquire);
    }
} // namespace astia::io::aio::runner
