#include "common.hpp"

namespace astia::io::aio::operations {
    struct recv_view : op_view {
        using op_view::op_view;
    };

    struct recv : handler<recv, opcode::recv, recv_view> {
        static core::task<aio_result> invoke([[maybe_unused]] ring::ring_slot& slot,
                                             [[maybe_unused]] astia_rings*     ring,
                                             recv_view                         view,
                                             core::cltoken token) noexcept {
            co_return submit_io(slot, ring, view.raw, ::astia::io::direction::input,
                                false, token)
                ? aio_result::pending
                : aio_result::retry;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor recv_descriptor = recv::descriptor;
} // namespace astia::io::aio::operations
