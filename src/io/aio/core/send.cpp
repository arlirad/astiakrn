#include "common.hpp"

namespace astia::io::aio::operations {
    struct send_view : op_view {
        using op_view::op_view;
    };

    struct send : handler<send, opcode::send, send_view> {
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             send_view                         view,
                                             core::cltoken token) noexcept {
            co_return submit_io(slot, ring, view.raw, ::astia::io::direction::output,
                                false, token)
                ? aio_result::pending
                : aio_result::retry;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor send_descriptor = send::descriptor;
} // namespace astia::io::aio::operations
