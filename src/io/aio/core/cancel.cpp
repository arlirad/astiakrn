#include <astia/atomic.hpp>

#include "../runner.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct cancel_view : op_view {
        using op_view::op_view;

        u64 target() const {
            return offset();
        }
    };

    struct cancel : handler<cancel, opcode::cancel, cancel_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               cancel_view view, [[maybe_unused]] core::cltoken token) noexcept {
            const u64 target = view.target();

            for (u32 i = 0; i < parked_operation_slots; ++i) {
                parked_op& p = slot.park[i];

                u64 generation = 0;

                ::astia::io::operation* claimed_operation = nullptr;

                mm::shptr<fs::open_file> claimed_handle;

                {
                    ring::ring_guard guard(slot.lock);

                    if (p.used && p.type == parked_op::kind::operation && !p.done &&
                        p.operation != nullptr &&
                        p.operation->request().user_data() == target &&
                        p.owner == parked_op::claim::none && !p.resuming) {
                        if (p.generation == 0)
                            p.generation = 1;

                        p.slot             = &slot;
                        generation         = p.generation;
                        p.owner            = parked_op::claim::cancellation;
                        p.claim_generation = generation;

                        claimed_operation = p.operation;
                        claimed_handle    = p.handle;
                    }
                }

                if (generation != 0) {
                    ring::cq_reservation ack{};

                    if (!ring::cq_reserve(slot, ring, 1, ack)) {
                        ring::ring_guard guard(slot.lock);

                        if (p.generation == generation &&
                            p.claim_generation == generation)
                            p.owner = parked_op::claim::none;

                        co_return aio_result::retry;
                    }

                    (void) claimed_operation->request().cancel_device(
                        false, astia::core::cancel_reason::request);
                    claimed_operation->request().acknowledge();

                    // Let the owning file release the entry the request was
                    // parked in.  The entry holds a counted reference, so
                    // waiting for a later submit() re-drive would leak the
                    // slot when cancellation is the end of the flight.
                    if (claimed_handle)
                        claimed_handle->cancel(claimed_operation->request());

                    dispatch::complete_control(proc::current_process(), ring, p,
                                               -ECANCELED, generation,
                                               parked_op::claim::cancellation);

                    if (!ring::cq_post_reserved(ack, view.user_data(), 0)) {
                        ring::cq_release(ack);

                        co_return aio_result::retry;
                    }

                    co_return aio_result::pending;
                }

                bool oom_match = false;

                {
                    ring::ring_guard guard(slot.lock);

                    oom_match = p.used && p.type == parked_op::kind::oom_completion &&
                                !p.done && p.pending_cqe && p.pending_user_data == target;
                }

                if (oom_match) {
                    ring::cq_reservation ack{};

                    if (!ring::cq_reserve(slot, ring, 1, ack))
                        co_return aio_result::retry;

                    bool still_match = false;

                    {
                        ring::ring_guard guard(slot.lock);

                        still_match =
                            p.used && p.pending_cqe && p.pending_user_data == target;

                        if (still_match)
                            p.pending_result = -ECANCELED;
                    }

                    if (!still_match) {
                        ring::cq_release(ack);

                        co_return -ENOENT;
                    }

                    if (!publish_pending(ring, p)) {
                        ring::cq_release(ack);

                        co_return aio_result::retry;
                    }

                    if (!ring::cq_post_reserved(ack, view.user_data(), 0)) {
                        ring::cq_release(ack);

                        co_return aio_result::retry;
                    }

                    co_return aio_result::pending;
                }
            }

            mm::shptr<core::clsource> target_source;

            {
                ring::ring_guard guard(slot.lock);

                for (runner::detached_state* entry = slot.detached_head; entry != nullptr;
                     entry                         = entry->next) {
                    if (entry->user_data == target &&
                        entry->cancel.get() != token.source()) {
                        target_source = entry->cancel;

                        break;
                    }
                }
            }

            if (target_source) {
                // The target publishes its own -ECANCELED when it finishes;
                // this SQE only needs its own completion slot.
                ring::cq_reservation ack{};

                if (!ring::cq_reserve(slot, ring, 1, ack))
                    co_return aio_result::retry;

                target_source->cancel(astia::core::cancel_reason::request);

                if (!ring::cq_post_reserved(ack, view.user_data(), 0)) {
                    ring::cq_release(ack);

                    co_return aio_result::retry;
                }

                co_return aio_result::pending;
            }

            co_return -ENOENT;
        }
    };

    extern const operation_descriptor cancel_descriptor = cancel::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(cancel);
} // namespace astia::io::aio::operations
