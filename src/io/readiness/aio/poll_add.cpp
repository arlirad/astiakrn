#include "../../aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct poll_add_view : op_view {
        using op_view::op_view;
    };

    struct poll_add : handler<poll_add, opcode::poll_add, poll_add_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               poll_add_view view, [[maybe_unused]] core::cltoken token) noexcept {
            auto* const owner = owner_of(slot);
            if (owner == nullptr)
                co_return -ESRCH;

            const mm::shptr<fs::open_file> handle = dispatch::file_for(owner, view.fd());
            if (!handle)
                co_return POLLNVAL;

            const u32 generation = ready_generation();
            const u32 ready      = handle->poll(view.aux());
            if (ready != 0)
                co_return static_cast<i32>(ready);

            ring::ring_guard claim_guard(slot.lock);
            parked_op*       p = ring::acquire_park_slot(slot);
            if (p == nullptr)
                co_return -EBUSY;

            const u32 park_index      = static_cast<u32>(p - slot.park);
            const u64 park_generation = p->generation;

            p->owner = parked_op::claim::resume;

            claim_guard.unlock();

            auto* operation = new ::astia::io::operation(nullptr, 0, 0, view.user_data(),
                                                         ::astia::io::direction::input);

            ring::ring_guard guard(slot.lock);

            if (!p->used || p->generation != park_generation ||
                p->owner != parked_op::claim::resume) {
                guard.unlock();
                delete operation;

                co_return -EBUSY;
            }

            p->owner = parked_op::claim::none;

            p->type                 = parked_op::kind::operation;
            p->done                 = false;
            p->resuming             = false;
            p->control              = true;
            p->signal_interruptible = true;
            p->readiness            = true;
            p->poll_events          = view.aux();
            p->token                = {};
            p->fd                   = view.fd();
            p->handle               = handle;
            p->operation            = operation;

            if (p->operation == nullptr) {
                p->type              = parked_op::kind::oom_completion;
                p->pending_user_data = view.user_data();
                p->pending_result    = -ENOMEM;
                p->pending_cqe       = true;

                guard.unlock();
                (void) dispatch::publish_pending(ring, *p);

                co_return aio_result::pending;
            }

            p->operation->heap_owned(true);
            ring::note_signalable(slot, park_index);
            guard.unlock();
            publish_waiter_hint(slot, park_index, handle->parent().get());

            if (ready_generation() != generation)
                dispatch::resume_parked(owner, ring, *p, &slot, park_generation);

            co_return aio_result::pending;
        }
    };

    extern const operation_descriptor poll_add_descriptor = poll_add::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(poll_add);
} // namespace astia::io::aio::operations
