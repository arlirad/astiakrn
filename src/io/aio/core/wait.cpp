#include "common.hpp"

namespace astia::io::aio::operations {
    struct wait_view : op_view {
        using op_view::op_view;
    };

    struct wait : handler<wait, opcode::wait, wait_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               [[maybe_unused]] wait_view     view,
               [[maybe_unused]] core::cltoken token) noexcept {
            co_return -ENOSYS;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor wait_descriptor = wait::descriptor;
} // namespace astia::io::aio::operations
