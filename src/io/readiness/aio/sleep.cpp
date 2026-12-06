#include "../../aio/handler.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct sleep_view : op_view {
        using op_view::op_view;

        u64 deadline_or_ns() const {
            return offset();
        }

        u64 remaining() const {
            return address();
        }

        u32 sleep_flags() const {
            return op_flags();
        }
    };

    struct sleep : handler<sleep, opcode::sleep, sleep_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               sleep_view view, [[maybe_unused]] core::cltoken token) noexcept {
            if (view.fd() != -1 ||
                (view.remaining() == 0 ? view.length() != 0
                                       : view.length() != sizeof(u64)) ||
                (view.sleep_flags() & ~SLEEP_ABSOLUTE) != 0 || view.aux() != 0)
                co_return -EINVAL;

            if (view.remaining() != 0 && !memory::user_span_writable_ok(span<u8>::bytes(
                                             view.remaining(), sizeof(u64))))
                co_return -EFAULT;

            if (arch::timer_hz() == 0)
                co_return -EIO;

            const bool absolute = (view.sleep_flags() & SLEEP_ABSOLUTE) != 0;
            const u64  now      = dispatch::poll_now_ns();

            if ((!absolute && view.deadline_or_ns() == 0) ||
                (absolute && view.deadline_or_ns() <= now))
                co_return 0;

            parked_op* p = nullptr;

            for (u32 i = 0; i < parked_operation_slots; ++i) {
                if (!slot.park[i].used) {
                    p = &slot.park[i];

                    break;
                }
            }

            if (p == nullptr)
                co_return -EBUSY;

            p->used                 = true;
            p->type                 = parked_op::kind::operation;
            p->done                 = false;
            p->resuming             = false;
            p->control              = true;
            p->signal_interruptible = true;
            p->sleeping             = true;
            p->sleep_absolute       = absolute;
            p->token                = {};
            p->sleep_deadline       = absolute ? view.deadline_or_ns()
                                               : (UINT64_MAX - now < view.deadline_or_ns()
                                                      ? UINT64_MAX
                                                      : now + view.deadline_or_ns());
            p->sleep_remaining_user = absolute ? 0 : view.remaining();
            p->fd                   = -1;
            p->operation = new ::astia::io::operation(nullptr, 0, 0, view.user_data(),
                                                      ::astia::io::direction::input);

            if (p->operation == nullptr) {
                p->type = parked_op::kind::oom_completion;

                if (cq_post_guarded(ring, view.user_data(), -ENOMEM)) {
                    p->done = true;
                }
                else {
                    p->pending_cqe       = true;
                    p->pending_user_data = view.user_data();
                    p->pending_result    = -ENOMEM;
                }

                co_return aio_result::pending;
            }

            p->operation->heap_owned(true);
            ring::note_armed(slot, static_cast<u32>(p - slot.park));
            ring::note_signalable(slot, static_cast<u32>(p - slot.park));

            co_return aio_result::pending;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor sleep_descriptor = sleep::descriptor;
} // namespace astia::io::aio::operations
