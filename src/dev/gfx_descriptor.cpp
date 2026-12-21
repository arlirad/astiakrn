#include <astia/api/aio.h>
#include <astia/api/errno.h>
#include <astia/fs.hpp>
#include <astia/gfx/descriptor.hpp>
#include <astia/init.hpp>
#include <astia/mm/share.hpp>

#include "../proc/fd_table.hpp"
#include "../proc/proc.hpp"
#include "../proc/process.hpp"

// The descriptor-table half of GFX_IOCTL_EXPORT_BUFFER.  gfx owns the buffer
// file but cannot touch proc, so this layer installs the hooks.

namespace astia::dev {
    namespace {
        i32 install_buffer_descriptor(void*, const mm::shptr<fs::file>& file,
                                      u32 status_flags) {
            proc::process* current = proc::current_process();
            if (current == nullptr)
                return -ESRCH;

            auto handle = mm::share<fs::open_file>(
                file, static_cast<fs::open_file_status_flags>(status_flags));
            if (!handle)
                return -ENOMEM;

            for (i32 fd = 3; fd < static_cast<i32>(proc::max_process_fds); ++fd) {
                // The buffer fd is a capability: never leak it across exec.
                if (!current->descriptor(fd_t{fd}) &&
                    current->set_descriptor(fd_t{fd}, handle, ASTIA_FD_CLOEXEC))
                    return fd;
            }

            return -EMFILE;
        }

        mm::shptr<fs::file> resolve_buffer_descriptor(void*, i32 fd) {
            proc::process* current = proc::current_process();
            if (current == nullptr)
                return {};

            const auto handle = current->descriptor(fd_t{fd});
            if (!handle)
                return {};

            return handle->parent();
        }
    } // namespace

    core::task<void> step_gfx_descriptor(init::context&) {
        gfx::descriptor_ops ops{};

        ops.install = &install_buffer_descriptor;
        ops.resolve = &resolve_buffer_descriptor;

        gfx::set_descriptor_ops(ops);

        co_return error_t::enone;
    }
} // namespace astia::dev

ASTIA_INIT_STEP(devices, gfx_descriptor, astia::dev::step_gfx_descriptor, "fs",
                "gfx_node")
