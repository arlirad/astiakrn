#include "runner.hpp"

#include <astia/api/errno.h>
#include <astia/arch/timer.hpp>
#include <astia/core/det_task.hpp>

#include "ring.hpp"

#include <new>

namespace astia::io::aio::runner {
    namespace {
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

    bool reclaim_pending(ring::ring_slot& slot, astia_rings* ring, bool force) {
        const astia::u64 now = astia::arch::timer_ns();

        bool reclaimed = false;

        for (astia::u32 index = 0; index < kernel_ring_max_entries; ++index) {
            ring::ring_slot::pending_detached_cqe& pending = slot.pending_detached[index];

            if (!pending.used || pending.ready)
                continue;

            if (!force && now < pending.deadline_ns)
                continue;

            detached_state* state = nullptr;

            for (detached_state* entry = slot.detached_head; entry != nullptr;
                 entry                 = entry->next) {
                if (entry->pending_index == index) {
                    state = entry;

                    break;
                }
            }

            if (state == nullptr)
                continue;

            // A parked operation is legitimately waiting for its device and
            // keeps its record; exit reclaims regardless because the process
            // is gone.
            bool parked = false;

            for (astia::u32 park = 0; park < ring::parked_slot_count; ++park) {
                const ring::parked_op& op = slot.park[park];

                if (op.used && op.type == ring::parked_op::kind::operation &&
                    op.token.source() == state->cancel.get()) {
                    parked = true;

                    break;
                }
            }

            if (parked && !force)
                continue;

            state->abandoned = true;

            if (state->cancel)
                state->cancel->cancel(core::cancel_reason::request);

            unlink(slot, state);
            slot.detached_ops.fetch_sub(1, astia::memory_order::acq_rel);

            if (!ring::cq_post(ring, pending.user_data, -ECANCELED)) {
                pending.result = -ECANCELED;
                pending.ready  = true;
            }
            else {
                pending = {};
            }

            reclaimed = true;
        }

        return reclaimed;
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
        if (!ring::reserve_detached_cqe(slot, sqe.user_data, completion_index)) {
            // No detached record is free.  Preserve the documented
            // submission contract: refuse the operation (it never runs) but
            // still consume the SQE with an -EBUSY completion when the CQ
            // can accept one.  A caller that has room for neither this CQE
            // nor a detached record gets a short submit return with the SQE
            // left queued, never a replayed side effect.
            return ring::cq_post(ring, sqe.user_data, -EBUSY);
        }

        state->pending_index = completion_index;

        // The submit batch holds the ring lock, so registration is serialized
        // against io_cancel and io_destroy.
        state->next        = slot.detached_head;
        slot.detached_head = state.get();

        slot.detached_ops.fetch_add(1, astia::memory_order::acq_rel);

        const core::det_task driver = core::det_task::then(
            static_cast<core::task<aio_result>&&>(operation),
            [state, slot_ptr = &slot, ring, sqe,
             completion_index](optional<aio_result> completed) {
                aio_result result =
                    completed ? completed.value : aio_result(completed.error);
                const core::cltoken token = runner::token(state.get());

                if (token.canceled() &&
                    !state->result_sealed.load(astia::memory_order::acquire))
                    result = aio_result(-ECANCELED);

                {
                    // The continuation resumes outside the submit batch, so
                    // the ring is re-locked only for publication.
                    ring::ring_guard guard(slot_ptr->lock);

                    // A reclaim may already have completed this operation: it
                    // unlinked the state, released the record and dropped the
                    // detached count.  This late continuation owns nothing.
                    if (state->abandoned)
                        return;

                    unlink(*slot_ptr, state.get());

                    if (result.kind() == aio_result::state::complete) {
                        // The continuation can run from another process's
                        // ready-queue poll; the slot is the stable handle to
                        // this ring, the user virtual address is not.  Host
                        // tests drive a slot without its embedded ring, so
                        // fall back to the ring pointer they pass.
                        const bool posted =
                            slot_ptr->layout.valid()
                                ? ring::cq_post(*slot_ptr, sqe.user_data, result.value())
                                : ring::cq_post(ring, sqe.user_data, result.value());
                        if (posted)
                            ring::release_detached_cqe(*slot_ptr, completion_index);
                        else
                            ring::publish_detached_cqe(*slot_ptr, completion_index,
                                                       result.value());
                    }
                    else {
                        // A parked completion is published by the parked-op
                        // machinery, which owns its own pending record.
                        ring::release_detached_cqe(*slot_ptr, completion_index);
                    }

                    slot_ptr->detached_ops.fetch_sub(1, astia::memory_order::acq_rel);
                }

                state->consumed.store(result.kind() != aio_result::state::retry,
                                      astia::memory_order::release);
            });

        if (!driver.started) {
            // launch runs under the ring lock, so the rollback needs no guard.
            unlink(slot, state.get());
            ring::release_detached_cqe(slot, completion_index);
            slot.detached_ops.fetch_sub(1, astia::memory_order::acq_rel);

            return false;
        }

        return state->consumed.load(astia::memory_order::acquire);
    }
} // namespace astia::io::aio::runner
