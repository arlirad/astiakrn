#include "common.hpp"

namespace astia::io::aio::operations {
    struct nop_view : op_view {
        using op_view::op_view;
    };

    struct nop : handler<nop, opcode::nop, nop_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               [[maybe_unused]] nop_view      view,
               [[maybe_unused]] core::cltoken token) noexcept {
            co_return 0;
        }
    };

    extern const operation_descriptor nop_descriptor = nop::descriptor;
    ASTIA_AIO_PUBLISH_HANDLER(nop);
} // namespace astia::io::aio::operations
