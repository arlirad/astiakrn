#include "common.hpp"

namespace astia::io::aio::operations {
    struct write_view : op_view {
        using op_view::op_view;
    };

    struct write : handler<write, opcode::write, write_view> {
        static core::task<aio_result> invoke(ring::ring_slot& slot, astia_rings* ring,
                                             write_view    view,
                                             core::cltoken token) noexcept {
            auto io = dispatch::prepare_file_io(slot, ring, view.raw,
                                                ::astia::io::direction::output, false);
            if (!io)
                co_return io.error;

            if (io.value.bytes == 0)
                co_return 0;

            const u64 limit = io.value.handle->mode().is_regular()
                                  ? dispatch::file_size_limit_for(slot.owner.get())
                                  : ~u64{0};

            auto result = co_await io.value.handle->writev(io.value.view(), view.offset(),
                                                           token, limit);
            if (!result)
                co_return result.error;

            co_return static_cast<i64>(result.value);
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor write_descriptor = write::descriptor;
} // namespace astia::io::aio::operations
