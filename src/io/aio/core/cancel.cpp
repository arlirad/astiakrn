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

            auto has_capacity = [&slot, ring](u32 count) {
                return cq_has_capacity(slot, ring, count);
            };

            for (u32 i = 0; i < parked_operation_slots; ++i) {
                parked_op& p = slot.park[i];

                if (p.used && p.type == parked_op::kind::operation && !p.done &&
                    p.operation != nullptr &&
                    p.operation->request().user_data() == target) {
                    // Cancellation needs two CQ slots.  Do not consume the
                    // SQE if either completion could be lost.
                    if (!has_capacity(2))
                        co_return aio_result::retry;

                    if (p.cancel)
                        (void) p.cancel->cancel(astia::core::cancel_reason::request);

                    (void) p.operation->request().cancel_device(
                        false, astia::core::cancel_reason::request);
                    p.operation->request().acknowledge();

                    // Let the owning file release the entry the request was
                    // parked in.  The entry holds a counted reference, so
                    // waiting for a later submit() re-drive would leak the
                    // slot when cancellation is the end of the flight.
                    if (p.handle)
                        p.handle->cancel(p.operation->request());

                    // A queued result already owns this operation's only
                    // completion.  Deliver that record as the cancellation
                    // instead of posting a second one for the same user_data.
                    if (p.pending_cqe) {
                        p.pending_result = -ECANCELED;

                        if (!publish_pending(ring, p))
                            co_return aio_result::retry;
                    }
                    else if (!cq_post(ring, target, -ECANCELED)) {
                        co_return aio_result::retry;
                    }

                    p.done = true;

                    co_return cq_post(ring, view.user_data(), 0) ? aio_result::pending
                                                                 : aio_result::retry;
                }

                if (p.used && p.type == parked_op::kind::oom_completion && !p.done &&
                    p.pending_cqe && p.pending_user_data == target) {
                    if (!has_capacity(2))
                        co_return aio_result::retry;

                    if (!publish_pending(ring, p))
                        co_return aio_result::retry;

                    co_return cq_post(ring, view.user_data(), 0) ? aio_result::pending
                                                                 : aio_result::retry;
                }
            }

            for (runner::detached_state* entry = slot.detached_head; entry != nullptr;
                 entry                         = entry->next) {
                if (entry->user_data != target || entry->cancel.get() == token.source())
                    continue;

                // The target publishes its own -ECANCELED when it finishes;
                // this SQE only needs its own completion slot.
                if (!has_capacity(1))
                    co_return aio_result::retry;

                const auto source = entry->cancel;

                source->cancel(astia::core::cancel_reason::request);

                co_return cq_post(ring, view.user_data(), 0) ? aio_result::pending
                                                             : aio_result::retry;
            }

            co_return -ENOENT;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor cancel_descriptor = cancel::descriptor;
} // namespace astia::io::aio::operations
