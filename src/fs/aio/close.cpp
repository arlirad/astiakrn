#include <astia/fs/mount.hpp>

#include "../../io/aio/handler.hpp"
#include "../locks.hpp"
#include "common.hpp"

namespace astia::io::aio::operations {
    struct close_view : op_view {
        using op_view::op_view;
    };

    struct close : handler<close, opcode::close, close_view> {
        static core::task<aio_result>
        invoke([[maybe_unused]] ring::ring_slot& slot, [[maybe_unused]] astia_rings* ring,
               close_view view, [[maybe_unused]] core::cltoken token) noexcept {
            proc::process* current = proc::current_process();
            auto           mapped  = mapper<fd_t>::from(view.fd());

            if (current == nullptr || !mapped.has_value)
                co_return -EBADF;

            auto handle = current->descriptor(mapped.value);
            if (!handle)
                co_return -EBADF;

            // POSIX record locks belong to the process and the inode: closing
            // any descriptor for the file drops all of them.
            const u32 device =
                handle->mount_owner() != nullptr ? handle->mount_owner()->device() : 0;

            fs::locks::release_file(device, fs::node_inode(*handle),
                                    raw_id(current->pid()));

            current->clear_descriptor(mapped.value);

            co_return 0;
        }
    };

    [[gnu::used, gnu::section("astia_aio_handlers")]]
    extern const operation_descriptor close_descriptor = close::descriptor;
} // namespace astia::io::aio::operations
